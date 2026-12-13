"""gemini_transcribe engine: request shape, response parsing and Cohere fallback."""

import asyncio
import base64
import json

import httpx
import pytest
from fastapi.testclient import TestClient

from app.ai_client import AIClientError
from app.config import AppConfig
from app.gemini_stt import FallbackSTT, GeminiTranscribeClient, _extract_text
from app.main import create_app
from test_api import StubTTS, StubYouTube, _make_dummy_wav


class LocalSTT:
    def __init__(self):
        self.calls = 0

    async def transcribe(self, wav_bytes):
        self.calls += 1
        return "kể chuyện Thạch Sanh"

    async def aclose(self):
        pass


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


def test_fallback_to_cohere():
    class Broken:
        async def transcribe(self, wav_bytes):
            raise AIClientError("timeout")

    local = LocalSTT()
    fb = FallbackSTT(Broken(), local, primary_name="gemini_transcribe", fallback_name="cohere_local")
    text, engine = asyncio.run(fb.transcribe_with_engine(b""))
    assert text == "kể chuyện Thạch Sanh" and engine == "cohere_local(fallback)" and local.calls == 1


def test_app_gemini_engine_and_fallback(tmp_path):
    cfg = AppConfig(data_dir=tmp_path, stt_engine="gemini_transcribe")
    cfg.ensure_directories()

    class Gemini:
        fail = False

        async def transcribe(self, wav_bytes):
            if self.fail:
                raise AIClientError("down")
            return "Thỏ ơi kể chuyện Tấm Cám đi nha"

        async def aclose(self):
            pass

    gem, local = Gemini(), LocalSTT()
    app = create_app(
        config=cfg, stt_client=local, gemini_stt_client=gem,
        youtube_resolver=StubYouTube(cfg.audio_cache_dir), tts_service=StubTTS(cfg.tts_cache_dir),
    )
    with TestClient(app) as client:
        health = client.get("/api/health").json()
        assert health["stt_engine"] == "gemini_transcribe"
        assert health["model"].startswith("gemini-transcribe-1")
        r = client.post("/api/voice/turn?dry_run=1", content=_make_dummy_wav()).json()
        assert r["action"] == "play_story" and "Tấm Cám" in r["transcript"] and local.calls == 0
        gem.fail = True
        r = client.post("/api/voice/turn?dry_run=1", content=_make_dummy_wav()).json()
        assert "Thạch Sanh" in r["transcript"] and local.calls == 1
        assert client.get("/api/health").json()["stt_last_engine"] == "cohere_local(fallback)"
    app.state.storage.close()


def test_app_gemini_without_key_uses_cohere(tmp_path):
    cfg = AppConfig(data_dir=tmp_path, stt_engine="gemini_transcribe")
    cfg.ensure_directories()
    app = create_app(config=cfg, stt_client=LocalSTT(), tts_service=StubTTS(cfg.tts_cache_dir))
    health = TestClient(app).get("/api/health").json()
    assert health["stt_engine"].startswith("cohere_local")
    app.state.storage.close()


def test_key_not_in_repr():
    assert "secret-xyz" not in repr(AppConfig(gemini_api_key="secret-xyz"))
