"""One-step multimodal AI client sending WAV audio directly to Gemini via OpenAI-compatible proxy."""

from __future__ import annotations

import base64
import logging
from typing import Any, Optional

import httpx

from .wav_utils import trim_wav_silence

logger = logging.getLogger(__name__)


class AIClientError(RuntimeError):
    """Raised when all configured AI models fail to process an audio turn."""


class AIClient:
    """Sends base64 WAV input_audio to /v1/chat/completions with keep-alive pooling & fallbacks."""

    def __init__(
        self,
        *,
        base_url: str,
        api_key: str,
        primary_model: str,
        fallback_models: list[str] | None = None,
        timeout_sec: float = 30.0,
        max_tokens: int = 140,
        temperature: float = 0.0,
        trim_silence: bool = True,
    ) -> None:
        self.base_url = base_url.rstrip("/")
        self.api_key = api_key
        self.primary_model = primary_model
        self.fallback_models = list(fallback_models or [])
        self.timeout_sec = timeout_sec
        self.max_tokens = max_tokens
        self.temperature = temperature
        self.trim_silence = trim_silence
        self._client: Optional[httpx.AsyncClient] = None

    def _get_client(self) -> httpx.AsyncClient:
        if self._client is None or self._client.is_closed:
            self._client = httpx.AsyncClient(
                timeout=self.timeout_sec,
                limits=httpx.Limits(
                    max_keepalive_connections=10,
                    max_connections=20,
                    keepalive_expiry=60.0,
                ),
            )
        return self._client

    async def aclose(self) -> None:
        if self._client is not None and not self._client.is_closed:
            await self._client.aclose()
        self._client = None

    def _model_candidates(self) -> list[str]:
        seen: set[str] = set()
        models: list[str] = []
        for model in [self.primary_model, *self.fallback_models]:
            m = model.strip()
            if m and m not in seen:
                seen.add(m)
                models.append(m)
        return models

    @staticmethod
    def _extract_content(payload: dict[str, Any]) -> str:
        choices = payload.get("choices") or []
        if not choices:
            raise ValueError("AI response missing choices")
        message = choices[0].get("message") or {}
        content = message.get("content")
        if isinstance(content, str):
            return content.strip()
        if isinstance(content, list):
            parts: list[str] = []
            for item in content:
                if isinstance(item, dict) and item.get("type") == "text":
                    parts.append(str(item.get("text", "")))
                elif isinstance(item, str):
                    parts.append(item)
            joined = "".join(parts).strip()
            if joined:
                return joined
        raise ValueError("AI response had empty message content")

    async def infer_audio_turn(
        self,
        *,
        wav_bytes: bytes,
        system_prompt: str,
        user_instruction: str = "Nghe giọng tiếng Việt của bé và chỉ trả về 1 JSON đúng chuẩn.",
    ) -> tuple[str, str]:
        """Trim silence, send WAV bytes via pooled HTTP keep-alive client, return (raw_text, model_used)."""
        payload_wav = trim_wav_silence(wav_bytes, pad_ms=150) if self.trim_silence else wav_bytes
        if len(payload_wav) < len(wav_bytes):
            logger.info(
                "Trimmed WAV silence: %d -> %d bytes (saved %.0f%%)",
                len(wav_bytes),
                len(payload_wav),
                (1.0 - len(payload_wav) / max(1, len(wav_bytes))) * 100.0,
            )

        b64_audio = base64.b64encode(payload_wav).decode("ascii")
        headers = {"Content-Type": "application/json"}
        if self.api_key:
            headers["Authorization"] = f"Bearer {self.api_key}"

        url = f"{self.base_url}/chat/completions"
        last_error: Exception | None = None
        client = self._get_client()

        for model in self._model_candidates():
            body: dict[str, Any] = {
                "model": model,
                "temperature": self.temperature,
                "max_tokens": self.max_tokens,
                "response_format": {"type": "json_object"},
                "messages": [
                    {"role": "system", "content": system_prompt},
                    {
                        "role": "user",
                        "content": [
                            {"type": "text", "text": user_instruction},
                            {
                                "type": "input_audio",
                                "input_audio": {
                                    "data": b64_audio,
                                    "format": "wav",
                                },
                            },
                        ],
                    },
                ],
            }

            for attempt_without_rf in (False, True):
                req_body = dict(body)
                if attempt_without_rf:
                    req_body.pop("response_format", None)

                try:
                    resp = await client.post(url, headers=headers, json=req_body)
                except httpx.HTTPError as exc:
                    last_error = exc
                    logger.warning(
                        "AI request network error on model=%s: %s",
                        model,
                        type(exc).__name__,
                    )
                    break

                if resp.status_code == 200:
                    try:
                        data = resp.json()
                        text = self._extract_content(data)
                        return text, model
                    except Exception as exc:
                        last_error = exc
                        logger.warning(
                            "AI response parse error on model=%s: %s",
                            model,
                            type(exc).__name__,
                        )
                        break

                # If response_format is rejected by upstream, retry once without it.
                if (
                    resp.status_code == 400
                    and not attempt_without_rf
                    and "response_format" in resp.text.lower()
                ):
                    continue

                last_error = RuntimeError(
                    f"AI proxy HTTP {resp.status_code} on model={model}"
                )
                logger.warning(
                    "AI proxy returned status=%d on model=%s",
                    resp.status_code,
                    model,
                )
                break

        raise AIClientError(f"All AI models failed: {last_error}")
