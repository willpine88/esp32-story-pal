#!/usr/bin/env python3
"""Compare gemini_transcribe vs local Cohere STT on the same WAV clips.

Runs both engines directly (no backend turn), with the same vocabulary the backend
uses, and prints per-clip transcript, latency and rule intent. Reads GEMINI_API_KEY
and STT_BASE_URL from the environment; never prints the key.

Usage (inside the container):
    python scripts/compare_stt.py /data/cache/voice_debug/*.wav --rounds 2 --tsv /data/cache/stt_compare.tsv
"""

from __future__ import annotations

import argparse
import asyncio
import os
import statistics
import sys
import time
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parents[1]))

from app.ai_client import AIClientError  # noqa: E402
from app.config import AppConfig  # noqa: E402
from app.gemini_stt import GeminiTranscribeClient  # noqa: E402
from app.intent_rules import parse_intent  # noqa: E402
from app.storage import Storage  # noqa: E402
from app.story_selector import format_announcement_title  # noqa: E402
from app.stt_client import LocalSTTClient  # noqa: E402


async def timed(client, wav: bytes) -> tuple[str, int]:
    t0 = time.perf_counter()
    try:
        text = await client.transcribe(wav)
    except AIClientError as exc:
        text = f"<ERR {exc}>"
    return text, int((time.perf_counter() - t0) * 1000)


async def main() -> int:
    ap = argparse.ArgumentParser()
    ap.add_argument("wavs", nargs="+", type=Path)
    ap.add_argument("--rounds", type=int, default=1)
    ap.add_argument("--tsv", type=Path)
    args = ap.parse_args()

    cfg = AppConfig.from_env()
    if not cfg.gemini_api_key:
        print("GEMINI_API_KEY missing", file=sys.stderr)
        return 2
    storage = Storage(cfg.db_path) if cfg.db_path.exists() else None
    stories = storage.list_stories() if storage else []

    def vocab() -> list[str]:
        out = []
        for s in stories:
            out.append(format_announcement_title(s.title, channel=s.channel))
            out.extend(h.strip() for h in s.query_hint.split("|") if h.strip())
        return out

    gem = GeminiTranscribeClient(
        cfg.gemini_api_key, model=cfg.gemini_stt_model, language_codes=cfg.gemini_stt_languages,
        timeout_sec=max(cfg.gemini_stt_timeout_sec, 15.0), vocabulary=vocab,
    )
    coh = LocalSTTClient(cfg.stt_base_url, cfg.stt_timeout_sec)
    lat: dict[str, list[int]] = {"cohere": [], "gemini": []}
    rows = []
    try:
        for rnd in range(args.rounds):
            for wav_path in args.wavs:
                if not wav_path.exists():  # voice_debug rotates while live turns arrive
                    continue
                wav = wav_path.read_bytes()
                c_text, c_ms = await timed(coh, wav)
                g_text, g_ms = await timed(gem, wav)
                lat["cohere"].append(c_ms)
                if not g_text.startswith("<ERR"):
                    lat["gemini"].append(g_ms)
                c_int = parse_intent(c_text, stories=stories).action
                g_int = parse_intent(g_text, stories=stories).action if not g_text.startswith("<ERR") else "-"
                row = (rnd, wav_path.name, c_ms, c_int, c_text, g_ms, g_int, g_text)
                rows.append(row)
                print("\t".join(str(x) for x in row), flush=True)
    finally:
        await gem.aclose()
        await coh.aclose()
    for name, vals in lat.items():
        if vals:
            vals_sorted = sorted(vals)
            p90 = vals_sorted[min(len(vals_sorted) - 1, int(0.9 * len(vals_sorted)))]
            print(f"{name}: n={len(vals)} median={statistics.median(vals):.0f}ms p90={p90}ms max={max(vals)}ms")
    if args.tsv:
        with args.tsv.open("w", encoding="utf-8") as fh:
            fh.write("round\tclip\tcohere_ms\tcohere_intent\tcohere_text\tgemini_ms\tgemini_intent\tgemini_text\n")
            for row in rows:
                fh.write("\t".join(str(x) for x in row) + "\n")
    return 0


if __name__ == "__main__":
    raise SystemExit(asyncio.run(main()))
