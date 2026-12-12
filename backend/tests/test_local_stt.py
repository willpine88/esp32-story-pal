"""Local voice pipeline and STT transport failures, without external services."""

import asyncio
import httpx
import pytest
from fastapi.testclient import TestClient

from app.ai_client import AIClientError
from app.config import AppConfig
from app.main import create_app
from app.stt_client import LocalSTTClient
from test_api import StubTTS, StubYouTube, _make_dummy_wav


def test_local_pipeline_and_silence_gate(tmp_path):
    cfg = AppConfig(data_dir=tmp_path)
    cfg.ensure_directories()

    class STT:
        calls = 0

        async def transcribe(self, wav_bytes):
            self.calls += 1
            return "Thỏ ơi kể chuyện Tấm Cám đi nha"

        async def aclose(self):
            pass

    stt = STT()
    yt = StubYouTube(cfg.audio_cache_dir)
    app = create_app(config=cfg, stt_client=stt, youtube_resolver=yt, tts_service=StubTTS(cfg.tts_cache_dir))
    # Prove local turns cannot accidentally call the retained Gemini client.
    async def fail_proxy(**kwargs):
        raise AssertionError("Local pipeline contacted Gemini")
    app.state.ai.infer_audio_turn = fail_proxy
    with TestClient(app) as client:
        assert client.get("/api/health").json()["model"] == "CohereLabs/cohere-transcribe-2.0 + rules"
        response = client.post("/api/voice/turn?dry_run=1", content=_make_dummy_wav(), headers={"Content-Type": "audio/wav"})
        assert response.status_code == 200
        result = response.json()
        assert result["action"] == "play_story"
        assert yt.calls == ["Tấm Cám"]
        assert "stt" in result["timings"]
        assert "intent" in result["timings"]
        assert "Thỏ" in result["transcript"]
        wav = _make_dummy_wav()
        response = client.post("/api/voice/turn?dry_run=1", content=wav[:44] + bytes(len(wav) - 44))
        assert response.json()["action"] == "retry"
        assert stt.calls == 1
    app.state.storage.close()


def test_local_unavailable_does_not_fall_back(tmp_path):
    cfg = AppConfig(data_dir=tmp_path)
    cfg.ensure_directories()

    class BrokenSTT:
        async def transcribe(self, wav_bytes):
            raise AIClientError("unavailable")

    app = create_app(config=cfg, stt_client=BrokenSTT(), tts_service=StubTTS(cfg.tts_cache_dir))
    response = TestClient(app).post("/api/voice/turn?dry_run=1", content=_make_dummy_wav())
    assert response.status_code == 502
    assert "Local speech" in response.json()["detail"]
    app.state.storage.close()


def test_invalid_provider_pair_fails_early(tmp_path):
    with pytest.raises(ValueError, match="STT_ENGINE"):
        create_app(config=AppConfig(data_dir=tmp_path, intent_engine="gemini"))


@pytest.mark.parametrize("mode", ["success", "http_error", "timeout", "bad_json", "bad_type"])
def test_stt_transport(mode):
    async def run():
        wav = _make_dummy_wav()
        def handler(request):
            assert request.url == "http://127.0.0.1:8421/transcribe"
            assert request.headers["content-type"] == "audio/wav"
            assert request.content[:4] == b"RIFF"
            if mode == "timeout":
                raise httpx.ReadTimeout("timed out")
            if mode == "http_error":
                return httpx.Response(503)
            if mode == "bad_json":
                return httpx.Response(200, content=b"not json")
            return httpx.Response(200, json={"text": "Tấm Cám" if mode == "success" else []})
        stt = LocalSTTClient("http://127.0.0.1:8421", timeout_sec=1)
        await stt._client.aclose()
        stt._client = httpx.AsyncClient(transport=httpx.MockTransport(handler))
        try:
            if mode == "success":
                assert await stt.transcribe(wav) == "Tấm Cám"
            else:
                with pytest.raises(AIClientError):
                    await stt.transcribe(wav)
        finally:
            await stt.aclose()
    asyncio.run(run())


def test_engine_env(monkeypatch):
    monkeypatch.setenv("STT_ENGINE", "gemini")
    monkeypatch.setenv("INTENT_ENGINE", "gemini")
    cfg = AppConfig.from_env()
    assert (cfg.stt_engine, cfg.intent_engine) == ("gemini", "gemini")
