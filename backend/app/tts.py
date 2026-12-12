"""Vietnamese TTS generator for Bé Thỏ using edge-tts + SHA-256 disk cache + pre-warming."""

from __future__ import annotations

import asyncio
import hashlib
import logging
import os
import tempfile
from pathlib import Path
from typing import Sequence

import edge_tts

logger = logging.getLogger(__name__)

# Standardized short replies for repeated actions so TTS cache hits are 0 ms
STANDARD_ACTION_REPLIES: dict[str, str] = {
    "pause": "Thỏ tạm dừng truyện nhé!",
    "resume": "Thỏ kể tiếp cho bé nghe nhé!",
    "next": "Thỏ đổi truyện khác cho bé nghe nha!",
    "volume_up": "Thỏ vặn to hơn cho bé nha!",
    "volume_down": "Thỏ vặn nhỏ lại cho bé nha!",
    "reject": "Thỏ chỉ biết kể chuyện cổ tích thôi nè, bé muốn nghe Tấm Cám hay Thạch Sanh?",
    "suggest": "Bé muốn Thỏ kể chuyện Tấm Cám, Sơn Tinh Thủy Tinh hay Cô Bé Quàng Khăn Đỏ nè?",
    "not_found": "Thỏ chưa tìm thấy truyện an toàn đó, bé nghe Tấm Cám hoặc Cây Tre Trăm Đốt nha?",
    "no_carrots": "Hết cà rốt rồi! Bé làm nhiệm vụ để có thêm cà rốt nhé!",
    "retry": "Thỏ chưa nghe rõ, bé nói lại to hơn nha!",
    "low_battery": "Thỏ sắp hết pin rồi, cắm sạc cho Thỏ nhé!",
    # Instant filler while a story that is not cached yet is fetched in the background.
    "searching": "Để Thỏ tìm truyện nhé!",
    # Generic play line used when the title-specific line is not synthesized yet.
    "play_generic": "Thỏ kể chuyện cho bé nghe nha!",
}

COMMON_SLEEP_MINUTES: tuple[int, ...] = (5, 10, 15, 20, 30, 45, 60)


def format_play_story_reply(story_query: str) -> str:
    """Canonical short announcement for play_story to maximize TTS cache hits."""
    clean = " ".join((story_query or "").strip().split())
    if not clean:
        return STANDARD_ACTION_REPLIES["suggest"]
    return f"Thỏ mở chuyện {clean} cho bé nghe nha!"


def format_sleep_timer_reply(minutes: int) -> str:
    """Canonical short reply for sleep_timer to maximize TTS cache hits."""
    safe_min = max(1, min(int(minutes), 180))
    return f"Thỏ hẹn giờ ngủ {safe_min} phút cho bé nha!"


def build_prewarm_phrases(
    curated_tales: Sequence[str] = (), story_titles: Sequence[str] = ()
) -> list[str]:
    """Build deduplicated list of common Bé Thỏ phrases to pre-warm on container startup."""
    phrases: list[str] = list(STANDARD_ACTION_REPLIES.values())
    for mins in COMMON_SLEEP_MINUTES:
        phrases.append(format_sleep_timer_reply(mins))
    for tale in [*curated_tales, *story_titles]:
        clean = " ".join(tale.strip().split())
        if clean:
            phrases.append(format_play_story_reply(clean))
    # Deduplicate preserving order
    seen: set[str] = set()
    result: list[str] = []
    for p in phrases:
        if p not in seen:
            seen.add(p)
            result.append(p)
    return result


def _looks_like_mp3(path: Path) -> bool:
    """Check whether file starts with an ID3 tag or MPEG audio frame sync."""
    try:
        with path.open("rb") as fh:
            head = fh.read(4)
    except OSError:
        return False
    if len(head) < 3:
        return False
    if head[:3] == b"ID3":
        return True
    return head[0] == 0xFF and (head[1] & 0xE0) == 0xE0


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

    def is_cached(self, text: str) -> bool:
        clean_text = " ".join(text.strip().split()) or "Bé muốn nghe chuyện cổ tích nào nè?"
        final_path = self.cache_dir / f"{self.compute_id(clean_text)}.mp3"
        return final_path.is_file() and final_path.stat().st_size > 0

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

            fd_raw, raw_name = tempfile.mkstemp(
                prefix=f"tts_raw_{tts_id}_", suffix=".mp3", dir=str(self.cache_dir)
            )
            os.close(fd_raw)
            fd_out, out_name = tempfile.mkstemp(
                prefix=f"tts_out_{tts_id}_", suffix=".mp3", dir=str(self.cache_dir)
            )
            os.close(fd_out)
            raw_path = Path(raw_name)
            out_path = Path(out_name)

            try:
                last_tts_err: Exception | None = None
                attempts = 4
                for attempt in range(attempts):
                    try:
                        communicate = edge_tts.Communicate(text=clean_text, voice=self.voice)
                        await communicate.save(str(raw_path))
                        if raw_path.is_file() and raw_path.stat().st_size > 0:
                            last_tts_err = None
                            break
                    except Exception as exc:
                        last_tts_err = exc
                        if attempt < attempts - 1:
                            await asyncio.sleep(0.2)
                if last_tts_err is not None:
                    raise last_tts_err

                # edge-tts natively outputs 24 kHz mono 48 kbps MP3; skip ffmpeg when valid MP3.
                if _looks_like_mp3(raw_path):
                    os.replace(str(raw_path), str(final_path))
                    return tts_id, final_path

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

    async def prewarm(self, phrases: Sequence[str], *, concurrency: int = 2) -> int:
        """Warm missing TTS phrases in the background without failing startup."""
        missing = [p for p in phrases if p and not self.is_cached(p)]
        if not missing:
            logger.info("TTS pre-warm: all %d common phrases already cached", len(phrases))
            return 0

        sem = asyncio.Semaphore(max(1, concurrency))
        warmed = 0

        async def _warm_one(phrase: str) -> None:
            nonlocal warmed
            async with sem:
                try:
                    await self.synthesize(phrase)
                    warmed += 1
                except asyncio.CancelledError:
                    raise
                except Exception as exc:
                    logger.debug("TTS pre-warm skipped '%s': %s", phrase[:40], exc)

        await asyncio.gather(*(_warm_one(p) for p in missing))
        logger.info("TTS pre-warm complete: warmed %d/%d phrases", warmed, len(missing))
        return warmed
