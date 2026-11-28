"""Secure HTTP Range file streaming for MP3 audio and TTS cache."""

from __future__ import annotations

import os
import re
from pathlib import Path
from typing import Iterator

from fastapi import HTTPException, Request, Response
from fastapi.responses import StreamingResponse

SAFE_ID_RE = re.compile(r"^[A-Za-z0-9_-]{1,80}$")
RANGE_HEADER_RE = re.compile(r"^bytes=(\d*)-(\d*)$")
CHUNK_SIZE = 65536


def resolve_safe_media_path(base_dir: Path, item_id: str, suffix: str = ".mp3") -> Path:
    """Validate an identifier and resolve a path strictly inside base_dir."""
    if not SAFE_ID_RE.match(item_id):
        raise HTTPException(status_code=400, detail="Invalid media identifier")
    resolved_base = base_dir.resolve()
    candidate = (resolved_base / f"{item_id}{suffix}").resolve()
    if not str(candidate).startswith(str(resolved_base) + os.sep):
        raise HTTPException(status_code=403, detail="Access denied")
    if not candidate.is_file():
        raise HTTPException(status_code=404, detail="Media file not found")
    return candidate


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
