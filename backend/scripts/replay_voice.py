#!/usr/bin/env python3
"""Replay recorded/synthetic WAVs against /api/voice/turn?dry_run=1 and print stage timings.

dry_run never writes history, never saves debug WAVs and never gates on/spends the carrot
wallet, so it is safe to run against the live dev backend.

Usage (inside the container):
    python scripts/replay_voice.py /data/cache/voice_debug/*.wav --rounds 3
    python scripts/replay_voice.py --base http://127.0.0.1:8420 my.wav
"""

from __future__ import annotations

import argparse
import os
import statistics
import sys
import time
from pathlib import Path

import httpx

STAGES = ("upload", "analyze", "stt", "intent", "llm", "story", "tts", "total")


def main() -> int:
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("wavs", nargs="+", type=Path)
    ap.add_argument("--base", default=f"http://127.0.0.1:{os.getenv('PORT', '8420')}")
    ap.add_argument("--token", default=os.getenv("DEVICE_TOKEN", ""))
    ap.add_argument("--rounds", type=int, default=1)
    args = ap.parse_args()

    headers = {"Content-Type": "audio/wav"}
    if args.token:
        headers["X-Device-Token"] = args.token

    per_stage: dict[str, list[int]] = {s: [] for s in STAGES}
    client_ms: list[int] = []
    with httpx.Client(base_url=args.base, timeout=60.0) as client:
        for rnd in range(args.rounds):
            for wav in args.wavs:
                data = wav.read_bytes()
                t0 = time.perf_counter()
                r = client.post("/api/voice/turn", params={"dry_run": "1"}, content=data, headers=headers)
                wall = int((time.perf_counter() - t0) * 1000)
                if r.status_code != 200:
                    print(f"{wav.name}: HTTP {r.status_code} {r.text[:120]}")
                    continue
                body = r.json()
                tm = body.get("timings") or {}
                client_ms.append(wall)
                for s in STAGES:
                    if s in tm:
                        per_stage[s].append(int(tm[s]))
                print(
                    f"r{rnd} {wav.name[:34]:34s} {len(data):7d}B wall={wall:5d} "
                    + " ".join(f"{s}={tm.get(s, '-')}" for s in STAGES)
                    + f" action={body.get('action')} transcript={body.get('transcript', '')[:40]!r}",
                    flush=True,
                )

    print("\nmedian over", len(client_ms), "turns:")
    for s in STAGES:
        if per_stage[s]:
            print(f"  {s:8s} {int(statistics.median(per_stage[s])):6d} ms")
    if client_ms:
        print(f"  {'wall':8s} {int(statistics.median(client_ms)):6d} ms")
    return 0


if __name__ == "__main__":
    sys.exit(main())
