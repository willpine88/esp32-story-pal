"""Vietnamese TTS generator for Bé Thỏ using edge-tts + ffmpeg MP3 transcode + SHA-256 disk cache."""

from __future__ import annotations

import asyncio
import hashlib
import os
import tempfile
from pathlib import Path

import edge_tts


class TTSService:
    """Synthesizes short Vietnamese replies into 24 kHz mono 48 kbps MP3 and caches by SHA-256."""

    def __init__(self, cache_dir: Path, voice: str = "vi-VN-HoaiMyNeural") -> None:
        self.cache_dir = cache_dir
        self.voice = voice
        self.cache_dir.mkdir(parents=True, exist_ok=True)
        self._locks: dict[str, asyncio.Lock] = {}

    def compute_id(self, text: str) -> str:
        normalized = " ".join(text.strip().split())
        digest = hashlib.sha256(f"{self.voice}:{normalized}".encode("utf-8")).hexdigest()
        return digest[:32]

    def _get_lock(self, tts_id: str) -> asyncio.Lock:
        lock = self._locks.get(tts_id)
        if lock is None:
            lock = asyncio.Lock()
            self._locks[tts_id] = lock
        return lock

    async def synthesize(self, text: str) -> tuple[str, Path]:
        """Return (tts_id, mp3_path) for the given Vietnamese reply text."""
        clean_text = " ".join(text.strip().split()) or "Bé muốn nghe chuyện cổ tích nào nè?"
        tts_id = self.compute_id(clean_text)
        final_path = self.cache_dir / f"{tts_id}.mp3"

        if final_path.is_file() and final_path.stat().st_size > 0:
            return tts_id, final_path

        lock = self._get_lock(tts_id)
        async with lock:
            if final_path.is_file() and final_path.stat().st_size > 0:
                return tts_id, final_path

            fd_raw, raw_name = tempfile.mkstemp(prefix=f"tts_raw_{tts_id}_", suffix=".mp3", dir=str(self.cache_dir))
            os.close(fd_raw)
            fd_out, out_name = tempfile.mkstemp(prefix=f"tts_out_{tts_id}_", suffix=".mp3", dir=str(self.cache_dir))
            os.close(fd_out)
            raw_path = Path(raw_name)
            out_path = Path(out_name)

            try:
                last_tts_err: Exception | None = None
                for attempt in range(3):
                    try:
                        communicate = edge_tts.Communicate(text=clean_text, voice=self.voice)
                        await communicate.save(str(raw_path))
                        if raw_path.is_file() and raw_path.stat().st_size > 0:
                            last_tts_err = None
                            break
                    except Exception as exc:
                        last_tts_err = exc
                        if attempt < 2:
                            await asyncio.sleep(0.4 * (attempt + 1))
                if last_tts_err is not None:
                    raise last_tts_err

                proc = await asyncio.create_subprocess_exec(
                    "ffmpeg",
                    "-y",
                    "-loglevel",
                    "error",
                    "-i",
                    str(raw_path),
                    "-vn",
                    "-ac",
                    "1",
                    "-ar",
                    "24000",
                    "-c:a",
                    "libmp3lame",
                    "-b:a",
                    "48k",
                    str(out_path),
                    stdout=asyncio.subprocess.PIPE,
                    stderr=asyncio.subprocess.PIPE,
                )
                _, stderr = await proc.communicate()
                if proc.returncode != 0 or not out_path.is_file() or out_path.stat().st_size == 0:
                    err_msg = stderr.decode("utf-8", errors="replace").strip()
                    raise RuntimeError(f"ffmpeg TTS transcode failed: {err_msg}")

                os.replace(str(out_path), str(final_path))
                return tts_id, final_path
            finally:
                for tmp in (raw_path, out_path):
                    if tmp.exists():
                        try:
                            tmp.unlink()
                        except OSError:
                            pass
