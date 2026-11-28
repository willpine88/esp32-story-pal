"""OTA firmware manager for ESP32 Wi-Fi updates."""

from __future__ import annotations

import hashlib
import json
import os
import re
import tempfile
from pathlib import Path

from fastapi import HTTPException

from .models import OtaMetadata
from .storage import utc_now_iso

VERSION_RE = re.compile(r"^[A-Za-z0-9._-]{1,48}$")


class OTAManager:
    """Handles validated .bin uploads, SHA-256 checksums, and metadata persistence."""

    def __init__(self, ota_dir: Path, max_bytes: int = 16 * 1024 * 1024) -> None:
        self.ota_dir = ota_dir
        self.max_bytes = max_bytes
        self.ota_dir.mkdir(parents=True, exist_ok=True)
        self.firmware_path = (self.ota_dir / "firmware.bin").resolve()
        self.meta_path = (self.ota_dir / "latest.json").resolve()

    def save_firmware(
        self,
        *,
        filename: str,
        content: bytes,
        version: str,
        notes: str = "",
    ) -> OtaMetadata:
        clean_name = os.path.basename(filename or "")
        if not clean_name.lower().endswith(".bin"):
            raise HTTPException(status_code=400, detail="Only .bin firmware files are allowed")

        clean_version = version.strip()
        if not VERSION_RE.match(clean_version):
            raise HTTPException(
                status_code=400,
                detail="Version must be 1-48 characters (letters, digits, '.', '_', '-')",
            )

        size = len(content)
        if size == 0:
            raise HTTPException(status_code=400, detail="Firmware file is empty")
        if size > self.max_bytes:
            raise HTTPException(
                status_code=413,
                detail=f"Firmware exceeds maximum allowed size ({self.max_bytes} bytes)",
            )

        clean_notes = notes.strip()[:500]
        sha256_hex = hashlib.sha256(content).hexdigest()
        uploaded_at = utc_now_iso()

        # Write firmware atomically to server-controlled path outside web root
        fd_bin, tmp_bin = tempfile.mkstemp(prefix="ota_", suffix=".bin", dir=str(self.ota_dir))
        try:
            with os.fdopen(fd_bin, "wb") as fh:
                fh.write(content)
            os.chmod(tmp_bin, 0o644)
            os.replace(tmp_bin, str(self.firmware_path))
        except Exception:
            if os.path.exists(tmp_bin):
                os.unlink(tmp_bin)
            raise

        meta = OtaMetadata(
            available=True,
            version=clean_version,
            notes=clean_notes,
            sha256=sha256_hex,
            size=size,
            uploaded_at=uploaded_at,
            download_url="/api/ota/firmware.bin",
        )

        fd_meta, tmp_meta = tempfile.mkstemp(prefix="ota_meta_", suffix=".json", dir=str(self.ota_dir))
        try:
            with os.fdopen(fd_meta, "w", encoding="utf-8") as fh:
                json.dump(meta.model_dump(), fh, ensure_ascii=False, indent=2)
            os.chmod(tmp_meta, 0o644)
            os.replace(tmp_meta, str(self.meta_path))
        except Exception:
            if os.path.exists(tmp_meta):
                os.unlink(tmp_meta)
            raise

        return meta

    def get_latest(self) -> OtaMetadata:
        if not self.meta_path.is_file() or not self.firmware_path.is_file():
            return OtaMetadata(available=False)
        try:
            data = json.loads(self.meta_path.read_text(encoding="utf-8"))
            meta = OtaMetadata.model_validate(data)
            meta.available = True
            meta.download_url = "/api/ota/firmware.bin"
            return meta
        except Exception:
            return OtaMetadata(available=False)

    def get_firmware_path(self) -> Path:
        resolved_base = self.ota_dir.resolve()
        candidate = self.firmware_path.resolve()
        if not str(candidate).startswith(str(resolved_base) + os.sep):
            raise HTTPException(status_code=403, detail="Access denied")
        if not candidate.is_file():
            raise HTTPException(status_code=404, detail="No firmware uploaded yet")
        return candidate
