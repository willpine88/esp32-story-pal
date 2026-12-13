"""gemini_transcribe engine: request shape, response parsing and retry on failure."""

import asyncio
import base64
import json

import httpx
import pytest
from fastapi.testclient import TestClient

from app.ai_client import AIClientError
from app.config import AppConfig
from app.gemini_stt import GeminiTranscribeClient, _extract_text
from app.main import create_app
from test_api import StubTTS, StubYouTube, _make_dummy_wav


async def _client(handler, **kw):
    stt = GeminiTranscribeClient("test-key", vocabulary=lambda: ["Chú Cuội Cung Trăng"], **kw)
    await stt._client.aclose()
    stt._client = httpx.AsyncClient(transport=httpx.MockTransport(handler))
    return stt


def test_request_shape_and_parse():
    seen = {}

    def handler(request):
        seen["url"] = str(request.url)
        seen["key"] = request.headers["x-goog-api-key"]
        seen["body"] = json.loads(request.content)
        return httpx.Response(200, json={"status": "completed", "steps": [{"content": [{"type": "text", "text": " Tấm Cám "}]}]})

    async def run():
        stt = await _client(handler)
        try:
            return await stt.transcribe(_make_dummy_wav())
        finally:
            await stt.aclose()

    assert asyncio.run(run()) == "Tấm Cám"
    assert seen["url"].endswith("/v1beta/interactions")
    assert seen["key"] == "test-key"
    body = seen["body"]
    assert body["model"] == "gemini-transcribe-1"
    audio = body["input"][0]
    assert audio["type"] == "audio" and audio["mime_type"] == "audio/wav"
    assert base64.b64decode(audio["data"])[:4] == b"RIFF"
    tc = body["generation_config"]["transcription_config"]
    assert tc["language_codes"] == ["vi-VN"]
    assert "Chú Cuội Cung Trăng" in tc["custom_vocabulary"] and "Bé Thỏ" in tc["custom_vocabulary"]


@pytest.mark.parametrize(
    "payload,text",
    [
        ({"output_text": "a"}, "a"),
        ({"outputs": [{"type": "text", "text": "b"}]}, "b"),
        ({"status": "completed", "steps": [{"type": "model_output", "content": [{"text": "c"}]}]}, "c"),
        ({"status": "completed", "id": "x"}, ""),
    ],
)
def test_extract_text_shapes(payload, text):
    assert _extract_text(payload) == text


@pytest.mark.parametrize("mode", ["http_error", "bad_json", "empty", "failed", "slow"])
def test_errors_raise(mode):
    async def handler(request):
        if mode == "http_error":
            return httpx.Response(400, json={"error": {"message": "bad"}})
        if mode == "bad_json":
            return httpx.Response(200, content=b"nope")
        if mode == "failed":
            return httpx.Response(200, json={"status": "failed"})
        if mode == "slow":
            await asyncio.sleep(1)
        return httpx.Response(200, json={"steps": []})

    async def run():
        stt = await _client(handler, timeout_sec=0.2)
        try:
            with pytest.raises(AIClientError):
                await stt.transcribe(_make_dummy_wav())
        finally:
            await stt.aclose()

    asyncio.run(run())


class FakeGemini:
    def __init__(self):
        self.calls = 0
        self.fail = False

    async def transcribe(self, wav_bytes):
        self.calls += 1
        if self.fail:
            raise AIClientError("Gemini STT failed: TimeoutError")
        return "Thỏ ơi kể chuyện Tấm Cám đi nha"

    async def aclose(self):
        pass


def test_app_gemini_pipeline_error_retry_and_silence_gate(tmp_path):
    cfg = AppConfig(data_dir=tmp_path)
    cfg.ensure_directories()
    gem = FakeGemini()
    yt = StubYouTube(cfg.audio_cache_dir)
    app = create_app(config=cfg, stt_client=gem, youtube_resolver=yt, tts_service=StubTTS(cfg.tts_cache_dir))

    async def fail_proxy(**kwargs):
        raise AssertionError("rules pipeline contacted the audio LLM")

    app.state.ai.infer_audio_turn = fail_proxy
    with TestClient(app) as client:
        health = client.get("/api/health").json()
        assert health["stt_engine"] == "gemini_transcribe"
        assert health["model"] == "gemini-transcribe-1 + rules"
        r = client.post("/api/voice/turn?dry_run=1", content=_make_dummy_wav())
        assert r.status_code == 200
        body = r.json()
        assert body["action"] == "play_story" and yt.calls == ["Tấm Cám"]
        assert "stt" in body["timings"] and "intent" in body["timings"]
        assert client.get("/api/health").json()["stt_last_status"] == "ok"
        # Error or timeout: no fallback engine, the device gets the normal retry reply.
        gem.fail = True
        r = client.post("/api/voice/turn?dry_run=1", content=_make_dummy_wav())
        assert r.status_code == 200 and r.json()["action"] == "retry"
        assert client.get("/api/health").json()["stt_last_status"].startswith("error")
        # Silent clip never reaches Gemini.
        calls = gem.calls
        wav = _make_dummy_wav()
        r = client.post("/api/voice/turn?dry_run=1", content=wav[:44] + bytes(len(wav) - 44))
        assert r.json()["action"] == "retry" and gem.calls == calls
    app.state.storage.close()


def test_app_without_key_returns_retry(tmp_path):
    cfg = AppConfig(data_dir=tmp_path)
    cfg.ensure_directories()
    app = create_app(config=cfg, tts_service=StubTTS(cfg.tts_cache_dir))
    with TestClient(app) as client:
        assert client.get("/api/health").json()["stt_engine"] == "gemini_transcribe (no key)"
        r = client.post("/api/voice/turn?dry_run=1", content=_make_dummy_wav())
        assert r.status_code == 200 and r.json()["action"] == "retry"
    app.state.storage.close()


def test_invalid_provider_pair_fails_early(tmp_path):
    with pytest.raises(ValueError, match="STT_ENGINE"):
        create_app(config=AppConfig(data_dir=tmp_path, stt_engine="cohere_local"))
    with pytest.raises(ValueError, match="STT_ENGINE"):
        create_app(config=AppConfig(data_dir=tmp_path, intent_engine="gemini"))


def test_engine_env(monkeypatch):
    monkeypatch.delenv("STT_ENGINE", raising=False)
    assert AppConfig.from_env().stt_engine == "gemini_transcribe"
    monkeypatch.setenv("STT_ENGINE", "gemini")
    monkeypatch.setenv("INTENT_ENGINE", "gemini")
    cfg = AppConfig.from_env()
    assert (cfg.stt_engine, cfg.intent_engine) == ("gemini", "gemini")


def test_key_not_in_repr():
    assert "secret-xyz" not in repr(AppConfig(gemini_api_key="secret-xyz"))
