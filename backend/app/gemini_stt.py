"""Gemini Transcribe (``gemini-transcribe-1``) speech-to-text, the only voice STT.

Calls the official Gemini Interactions API with inline base64 WAV (no file upload),
Vietnamese language hint and a custom vocabulary built from cached story titles.
Any error or timeout raises ``AIClientError``; the voice turn then answers with the
normal retry reply. The API key is read from the environment only and never logged.
"""

from __future__ import annotations

import asyncio
import base64
import logging
from collections.abc import Callable, Sequence
from typing import Any

import httpx

from .ai_client import AIClientError
from .wav_utils import trim_wav_silence

logger = logging.getLogger(__name__)

INTERACTIONS_URL = "https://generativelanguage.googleapis.com/v1beta/interactions"
MAX_VOCAB = 1000  # documented limit for custom_vocabulary

# Command words a 5-year-old uses with Bé Thỏ; always biased on top of story titles.
BASE_VOCABULARY: tuple[str, ...] = (
    "Bé Thỏ", "Thỏ ơi", "kể chuyện", "kể truyện", "chuyện khác", "truyện cổ tích",
    "tạm dừng", "dừng lại", "nghe tiếp", "tiếp tục", "to lên", "nhỏ lại",
    "hẹn giờ", "phút", "Tấm Cám", "Thạch Sanh", "Cô Bé Quàng Khăn Đỏ",
    "Cây Tre Trăm Đốt", "Ăn Khế Trả Vàng", "Sơn Tinh Thủy Tinh",
    "Sói Và Bảy Chú Dê Con", "Ba Chú Heo Con",
)


def _extract_text(payload: Any) -> str:
    """Pull transcript text from an Interactions response (SDK/REST shapes vary)."""
    if not isinstance(payload, dict):
        raise ValueError("response is not an object")
    status = payload.get("status")
    if status and status not in ("completed", "COMPLETED"):
        raise ValueError(f"interaction status {status}")
    if isinstance(payload.get("output_text"), str):
        return payload["output_text"]
    parts: list[str] = []
    for key in ("steps", "outputs"):
        for item in payload.get(key) or []:
            if not isinstance(item, dict):
                continue
            if item.get("type") in (None, "text", "model_output") and isinstance(item.get("text"), str):
                parts.append(item["text"])
            for content in item.get("content") or []:
                if isinstance(content, dict) and isinstance(content.get("text"), str):
                    parts.append(content["text"])
        if parts:
            break
    if not parts:
        if status in ("completed", "COMPLETED"):
            return ""  # completed with no steps: no speech in the clip
        raise ValueError("no transcript text in response")
    return " ".join(p.strip() for p in parts if p.strip())


class GeminiTranscribeClient:
    def __init__(
        self,
        api_key: str,
        *,
        model: str = "gemini-transcribe-1",
        language_codes: Sequence[str] = ("vi-VN",),
        timeout_sec: float = 6.0,
        vocabulary: Callable[[], Sequence[str]] | None = None,
        url: str = INTERACTIONS_URL,
    ) -> None:
        self.model = model
        self.language_codes = [c for c in language_codes if c]
        self.url = url
        self._vocabulary = vocabulary
        self._headers = {"x-goog-api-key": api_key, "Content-Type": "application/json"}
        self.timeout_sec = timeout_sec
        self._client = httpx.AsyncClient(timeout=httpx.Timeout(timeout_sec, connect=3.0))

    def _vocab(self) -> list[str]:
        terms: list[str] = list(BASE_VOCABULARY)
        if self._vocabulary is not None:
            try:
                terms.extend(self._vocabulary())
            except Exception:  # vocabulary is a hint; never fail the turn on it
                logger.exception("Gemini STT vocabulary provider failed")
        seen: set[str] = set()
        out: list[str] = []
        for term in terms:
            term = " ".join(str(term).split())[:80]
            if term and term.lower() not in seen:
                seen.add(term.lower())
                out.append(term)
        return out[:MAX_VOCAB]

    def build_body(self, wav_bytes: bytes) -> dict[str, Any]:
        cfg: dict[str, Any] = {"mode": "verbatim"}
        if self.language_codes:
            cfg["language_codes"] = self.language_codes
        vocab = self._vocab()
        if vocab:
            cfg["custom_vocabulary"] = vocab
        return {
            "model": self.model,
            "input": [
                {
                    "type": "audio",
                    "mime_type": "audio/wav",
                    "data": base64.b64encode(wav_bytes).decode("ascii"),
                }
            ],
            "generation_config": {"transcription_config": cfg},
        }

    async def transcribe(self, wav_bytes: bytes) -> str:
        if not self._headers["x-goog-api-key"]:
            raise AIClientError("Gemini STT failed: GEMINI_API_KEY missing")
        trimmed = trim_wav_silence(wav_bytes, pad_ms=150)
        try:
            # Hard wall-clock budget: httpx timeouts are per phase, not per request.
            response = await asyncio.wait_for(
                self._client.post(self.url, json=self.build_body(trimmed), headers=self._headers),
                timeout=self.timeout_sec,
            )
            if response.status_code >= 400:
                # Body may explain a bad request shape; it never contains the key.
                raise ValueError(f"HTTP {response.status_code}: {response.text[:300]}")
            transcript = _extract_text(response.json())
        except (asyncio.TimeoutError, httpx.HTTPError, ValueError, KeyError, TypeError) as exc:
            raise AIClientError(f"Gemini STT failed: {type(exc).__name__}: {str(exc)[:300]}") from exc
        logger.info("Gemini STT bytes=%d trimmed=%d transcript=%r", len(wav_bytes), len(trimmed), transcript[:300])
        return transcript.strip()[:300]

    async def aclose(self) -> None:
        await self._client.aclose()
