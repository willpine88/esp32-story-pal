"""Pure-Python WAV silence trimming to reduce upload/LLM latency without clipping speech."""

from __future__ import annotations

import array
import math
import struct
import sys


def _parse_pcm16_wav(wav_bytes: bytes) -> tuple[int, int, int, int, int] | None:
    """Parse a RIFF/WAVE buffer and return (channels, sample_rate, bits, data_offset, data_size).

    Returns None if the payload is not standard uncompressed 16-bit PCM WAV.
    """
    n = len(wav_bytes)
    if n < 44 or wav_bytes[:4] != b"RIFF" or wav_bytes[8:12] != b"WAVE":
        return None

    pos = 12
    channels = 0
    sample_rate = 0
    bits = 0
    audio_format = 0
    data_offset = -1
    data_size = 0

    while pos + 8 <= n:
        chunk_id = wav_bytes[pos : pos + 4]
        chunk_size = struct.unpack_from("<I", wav_bytes, pos + 4)[0]
        chunk_data_start = pos + 8
        if chunk_data_start > n:
            break

        if chunk_id == b"fmt " and chunk_size >= 16 and chunk_data_start + 16 <= n:
            audio_format, channels, sample_rate, _, _, bits = struct.unpack_from(
                "<HHIIHH", wav_bytes, chunk_data_start
            )
        elif chunk_id == b"data":
            data_offset = chunk_data_start
            data_size = min(chunk_size, n - chunk_data_start)
            break

        # Chunks are padded to even byte boundaries in RIFF
        pos = chunk_data_start + chunk_size + (chunk_size & 1)

    if (
        audio_format != 1
        or bits != 16
        or channels not in (1, 2)
        or sample_rate <= 0
        or data_offset < 0
        or data_size <= 0
    ):
        return None

    return channels, sample_rate, bits, data_offset, data_size


def _build_pcm16_wav(pcm_bytes: bytes, channels: int, sample_rate: int) -> bytes:
    """Wrap raw 16-bit PCM bytes in a canonical 44-byte RIFF/WAVE header."""
    bits = 16
    block_align = channels * (bits // 8)
    byte_rate = sample_rate * block_align
    data_size = len(pcm_bytes)
    header = struct.pack(
        "<4sI4s4sIHHIIHH4sI",
        b"RIFF",
        36 + data_size,
        b"WAVE",
        b"fmt ",
        16,
        1,
        channels,
        sample_rate,
        byte_rate,
        block_align,
        bits,
        b"data",
        data_size,
    )
    return header + pcm_bytes


def trim_wav_silence(
    wav_bytes: bytes,
    *,
    pad_ms: int = 150,
    frame_ms: int = 20,
    min_kept_ms: int = 250,
    min_saved_ms: int = 150,
) -> bytes:
    """Trim leading and trailing silence from 16-bit PCM WAV, preserving ``pad_ms`` on both ends.

    Runs in pure Python in a few milliseconds. Always returns the original bytes untouched
    if the WAV is non-PCM16, too short, all-silence, or trimming saves less than ``min_saved_ms``.
    """
    parsed = _parse_pcm16_wav(wav_bytes)
    if parsed is None:
        return wav_bytes

    channels, sample_rate, _, data_offset, data_size = parsed
    frame_bytes = channels * 2
    aligned_size = (data_size // frame_bytes) * frame_bytes
    if aligned_size <= 0:
        return wav_bytes

    total_frames = aligned_size // frame_bytes
    total_ms = (total_frames * 1000) // sample_rate
    if total_ms <= (pad_ms * 2 + min_kept_ms):
        return wav_bytes

    samples = array.array("h")
    samples.frombytes(wav_bytes[data_offset : data_offset + aligned_size])
    if sys.byteorder != "little":
        samples.byteswap()

    step_frames = max(1, (sample_rate * frame_ms) // 1000)
    step_samples = step_frames * channels
    total_samples = len(samples)

    frame_rms: list[float] = []
    for start in range(0, total_samples, step_samples):
        chunk = samples[start : start + step_samples]
        count = len(chunk)
        if count == 0:
            break
        mean = sum(chunk) / count
        acc = 0.0
        for s in chunk:
            diff = s - mean
            acc += diff * diff
        frame_rms.append(math.sqrt(acc / count))

    if not frame_rms:
        return wav_bytes

    max_rms = max(frame_rms)
    if max_rms < 120.0:
        # Pure silence or ultra-low noise — keep untouched so downstream decides safely.
        return wav_bytes

    sorted_rms = sorted(frame_rms)
    floor_idx = max(0, min(len(sorted_rms) - 1, int(len(sorted_rms) * 0.15)))
    noise_floor = sorted_rms[floor_idx]

    # Adaptive threshold: above ambient noise floor, capped below 25% of speech peak
    # so soft Vietnamese consonants/endings are never clipped.
    threshold = max(noise_floor * 2.2 + 40.0, min(max_rms * 0.08, 800.0), 150.0)
    threshold = min(threshold, max_rms * 0.25)

    first_active = -1
    last_active = -1
    for idx, rms in enumerate(frame_rms):
        if rms >= threshold:
            if first_active == -1:
                first_active = idx
            last_active = idx

    if first_active == -1 or last_active == -1:
        return wav_bytes

    pad_frames = max(1, (pad_ms + frame_ms - 1) // frame_ms)
    trim_start_idx = max(0, first_active - pad_frames)
    trim_end_idx = min(len(frame_rms), last_active + 1 + pad_frames)

    kept_frames = (trim_end_idx - trim_start_idx) * step_frames
    kept_ms = (kept_frames * 1000) // sample_rate
    saved_ms = total_ms - kept_ms
    if kept_ms < min_kept_ms or saved_ms < min_saved_ms:
        return wav_bytes

    byte_start = data_offset + trim_start_idx * step_samples * 2
    byte_end = min(data_offset + aligned_size, data_offset + trim_end_idx * step_samples * 2)
    if byte_end <= byte_start:
        return wav_bytes

    return _build_pcm16_wav(wav_bytes[byte_start:byte_end], channels, sample_rate)


class WavSpeechStats:
    """Cheap speech-energy summary of a PCM16 WAV used to skip the LLM on silence-only clips."""

    __slots__ = ("duration_ms", "sample_rate", "max_rms", "noise_floor", "voiced_ms", "valid")

    def __init__(self) -> None:
        self.duration_ms = 0
        self.sample_rate = 0
        self.max_rms = 0.0
        self.noise_floor = 0.0
        self.voiced_ms = 0
        self.valid = False

    @property
    def has_speech(self) -> bool:
        """True unless the clip is clearly silence / a single click.

        Conservative on purpose: unknown formats and anything with >= 160 ms of energy
        clearly above the clip's own noise floor go to the LLM.
        """
        if not self.valid:
            return True
        if self.max_rms < 120.0:
            return False
        return self.voiced_ms >= 160


def analyze_wav_speech(wav_bytes: bytes, *, frame_ms: int = 20) -> WavSpeechStats:
    """Measure duration, peak frame RMS, noise floor and voiced duration of a PCM16 WAV."""
    stats = WavSpeechStats()
    parsed = _parse_pcm16_wav(wav_bytes)
    if parsed is None:
        return stats
    channels, sample_rate, _, data_offset, data_size = parsed
    frame_bytes = channels * 2
    aligned_size = (data_size // frame_bytes) * frame_bytes
    if aligned_size <= 0:
        return stats

    samples = array.array("h")
    samples.frombytes(wav_bytes[data_offset : data_offset + aligned_size])
    if sys.byteorder != "little":
        samples.byteswap()

    step_samples = max(1, (sample_rate * frame_ms) // 1000) * channels
    frame_rms: list[float] = []
    for start in range(0, len(samples), step_samples):
        chunk = samples[start : start + step_samples]
        count = len(chunk)
        if count == 0:
            break
        mean = sum(chunk) / count
        acc = 0.0
        for s in chunk:
            diff = s - mean
            acc += diff * diff
        frame_rms.append(math.sqrt(acc / count))

    stats.valid = True
    stats.sample_rate = sample_rate
    stats.duration_ms = (len(samples) // channels) * 1000 // sample_rate
    if not frame_rms:
        return stats
    stats.max_rms = max(frame_rms)
    sorted_rms = sorted(frame_rms)
    stats.noise_floor = sorted_rms[max(0, min(len(sorted_rms) - 1, int(len(sorted_rms) * 0.15)))]
    # Never demand more than 30% of the loudest frame, so a clip that is speech end-to-end
    # (high p15 floor) still counts as voiced while a lone tap/click stays < 160 ms.
    threshold = min(max(stats.noise_floor * 2.5 + 40.0, 150.0), stats.max_rms * 0.3)
    voiced = sum(1 for r in frame_rms if r >= threshold)
    stats.voiced_ms = voiced * frame_ms
    return stats
