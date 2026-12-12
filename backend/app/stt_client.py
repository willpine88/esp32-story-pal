"""Loopback Cohere STT client; no proxy or external inference fallback."""

from __future__ import annotations

import logging

import httpx

from .ai_client import AIClientError
from .wav_utils import trim_wav_silence

logger = logging.getLogger(__name__)


class LocalSTTClient:
    def __init__(self, base_url: str, timeout_sec: float = 30.0) -> None:
        self.base_url = base_url.rstrip("/")
        self._client = httpx.AsyncClient(timeout=timeout_sec, trust_env=False)

    async def transcribe(self, wav_bytes: bytes) -> str:
        trimmed = trim_wav_silence(wav_bytes, pad_ms=150)
        try:
            response = await self._client.post(
                f"{self.base_url}/transcribe",
                content=trimmed,
                headers={"Content-Type": "audio/wav"},
            )
            response.raise_for_status()
            transcript = response.json()["text"]
            if not isinstance(transcript, str):
                raise ValueError("STT text must be a string")
            logger.info("Local STT bytes=%d trimmed=%d transcript=%r", len(wav_bytes), len(trimmed), transcript[:300])
            return transcript.strip()[:300]
        except (httpx.HTTPError, ValueError, KeyError, TypeError) as exc:
            raise AIClientError(f"Local STT failed: {type(exc).__name__}") from exc

    async def aclose(self) -> None:
        await self._client.aclose()
