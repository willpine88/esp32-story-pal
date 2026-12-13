"""Secure HTTP Range and progressive MP3 file streaming for story audio and TTS cache."""

from __future__ import annotations

import asyncio
import os
import re
import time
from dataclasses import dataclass, field
from pathlib import Path
from typing import AsyncIterator, Iterator, Optional

from fastapi import HTTPException, Request, Response
from fastapi.responses import StreamingResponse

SAFE_ID_RE = re.compile(r"^[A-Za-z0-9_-]{1,80}$")
RANGE_HEADER_RE = re.compile(r"^bytes=(\d*)-(\d*)$")
CHUNK_SIZE = 65536


@dataclass
class ProgressiveMediaState:
    """Tracks an active background transcode writing to ``part_path`` before renaming to ``final_path``."""

    story_id: str
    part_path: Path
    final_path: Path
    ready_event: asyncio.Event = field(default_factory=asyncio.Event)
    done: bool = False
    error: Optional[str] = None


def resolve_safe_media_paths(
    base_dir: Path,
    item_id: str,
    suffix: str = ".mp3",
) -> tuple[Path, Path]:
    """Validate an identifier and return ``(final_path, part_path)`` strictly inside ``base_dir``."""
    if not SAFE_ID_RE.match(item_id):
        raise HTTPException(status_code=400, detail="Invalid media identifier")
    resolved_base = base_dir.resolve()
    final_path = (resolved_base / f"{item_id}{suffix}").resolve()
    part_path = (resolved_base / f"{item_id}{suffix}.part").resolve()
    base_prefix = str(resolved_base) + os.sep
    if not str(final_path).startswith(base_prefix) or not str(part_path).startswith(base_prefix):
        raise HTTPException(status_code=403, detail="Access denied")
    return final_path, part_path


def resolve_safe_media_path(base_dir: Path, item_id: str, suffix: str = ".mp3") -> Path:
    """Validate an identifier and resolve an existing file strictly inside base_dir."""
    final_path, _ = resolve_safe_media_paths(base_dir, item_id, suffix=suffix)
    if not final_path.is_file():
        raise HTTPException(status_code=404, detail="Media file not found")
    return final_path


def _file_chunk_iterator(path: Path, start: int, length: int) -> Iterator[bytes]:
    remaining = length
    with path.open("rb") as fh:
        fh.seek(start)
        while remaining > 0:
            chunk = fh.read(min(CHUNK_SIZE, remaining))
            if not chunk:
                break
            remaining -= len(chunk)
            yield chunk


def build_range_response(
    request: Request,
    file_path: Path,
    *,
    media_type: str = "audio/mpeg",
    download_filename: str | None = None,
) -> Response:
    """Return a 200 or 206 StreamingResponse supporting HTTP Range requests."""
    if not file_path.is_file():
        raise HTTPException(status_code=404, detail="File not found")

    file_size = file_path.stat().st_size
    base_headers = {
        "Accept-Ranges": "bytes",
        "X-Content-Type-Options": "nosniff",
        "Cache-Control": "public, max-age=86400",
    }
    if download_filename:
        safe_name = re.sub(r"[^A-Za-z0-9._-]", "_", download_filename)
        base_headers["Content-Disposition"] = f'attachment; filename="{safe_name}"'

    range_header = request.headers.get("range")
    if not range_header:
        base_headers["Content-Length"] = str(file_size)
        return StreamingResponse(
            _file_chunk_iterator(file_path, 0, file_size),
            status_code=200,
            media_type=media_type,
            headers=base_headers,
        )

    match = RANGE_HEADER_RE.match(range_header.strip())
    if not match or file_size == 0:
        return Response(
            status_code=416,
            headers={"Content-Range": f"bytes */{file_size}"},
        )

    start_str, end_str = match.groups()
    if not start_str and not end_str:
        return Response(
            status_code=416,
            headers={"Content-Range": f"bytes */{file_size}"},
        )

    if start_str == "":
        # Suffix byte-range: bytes=-N
        suffix_len = int(end_str)
        if suffix_len <= 0:
            return Response(
                status_code=416,
                headers={"Content-Range": f"bytes */{file_size}"},
            )
        start = max(0, file_size - suffix_len)
        end = file_size - 1
    else:
        start = int(start_str)
        end = int(end_str) if end_str else file_size - 1
        if start >= file_size or start > end:
            return Response(
                status_code=416,
                headers={"Content-Range": f"bytes */{file_size}"},
            )
        end = min(end, file_size - 1)

    content_length = end - start + 1
    base_headers["Content-Range"] = f"bytes {start}-{end}/{file_size}"
    base_headers["Content-Length"] = str(content_length)

    return StreamingResponse(
        _file_chunk_iterator(file_path, start, content_length),
        status_code=206,
        media_type=media_type,
        headers=base_headers,
    )


async def _progressive_chunk_iterator(
    final_path: Path,
    part_path: Path,
    *,
    job: Optional[ProgressiveMediaState] = None,
    poll_interval: float = 0.05,
    idle_timeout_sec: float = 30.0,
) -> AsyncIterator[bytes]:
    """Stream bytes progressively from ``part_path`` across atomic rename to ``final_path`` until EOF.

    Closes the file handle between reads so ``os.replace(part_path, final_path)`` works cleanly
    on both Linux and Windows without handle contention.
    """
    pos = 0
    last_data_at = time.monotonic()

    while True:
        data = b""
        active_path: Optional[Path] = None

        # Prefer final_path first so the moment os.replace completes we drain the remaining tail.
        for candidate in (final_path, part_path):
            try:
                with candidate.open("rb") as fh:
                    fh.seek(pos)
                    data = fh.read(CHUNK_SIZE)
                    active_path = candidate
                    break
            except FileNotFoundError:
                continue
            except OSError:
                continue

        if data:
            pos += len(data)
            last_data_at = time.monotonic()
            yield data
            continue

        # No new bytes right now: check whether the file is finalized.
        if active_path == final_path:
            break

        if job is not None and job.done:
            # One final check in case rename landed right as job.done flipped.
            if final_path.is_file():
                continue
            break

        if job is None and not part_path.is_file() and not final_path.is_file():
            break

        if (time.monotonic() - last_data_at) >= idle_timeout_sec:
            break

        await asyncio.sleep(poll_interval)


def build_progressive_response(
    request: Request,
    final_path: Path,
    part_path: Path,
    *,
    job: Optional[ProgressiveMediaState] = None,
    media_type: str = "audio/mpeg",
    poll_interval: float = 0.05,
    idle_timeout_sec: float = 30.0,
) -> Response:
    """Serve normal HTTP 206 Range once finalized, or HTTP 200 chunked progressive stream while ``.part``.

    Returning HTTP 200 chunked (without Content-Length / Content-Range) while ``.part`` is growing
    ensures 100% compatibility with ESP32 v0.2.0 ``audio_player.cpp`` (which sends Range: bytes=0-32767
    and reads a 200 chunked response continuously to EOF without prematurely truncating at 32 KB).
    """
    if final_path.is_file():
        return build_range_response(request, final_path, media_type=media_type)

    if part_path.is_file() or (job is not None and not job.done):
        headers = {
            "X-Content-Type-Options": "nosniff",
            "Cache-Control": "no-store",
        }
        return StreamingResponse(
            _progressive_chunk_iterator(
                final_path,
                part_path,
                job=job,
                poll_interval=poll_interval,
                idle_timeout_sec=idle_timeout_sec,
            ),
            status_code=200,
            media_type=media_type,
            headers=headers,
        )

    raise HTTPException(status_code=404, detail="Media file not found")
