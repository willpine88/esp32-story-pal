"""Resident full Cohere Transcribe 2 GPU service, bound to loopback by systemd."""

from __future__ import annotations

import io
import logging
import os
import threading
import time
import wave
from contextlib import asynccontextmanager

import numpy as np
import torch
from fastapi import FastAPI, HTTPException, Request
from starlette.concurrency import run_in_threadpool
from transformers import AutoModelForSpeechSeq2Seq, AutoProcessor

MODEL_ID = "CohereLabs/cohere-transcribe-2.0"
MODEL_PATH = os.environ.get("ASR_MODEL_PATH", MODEL_ID)
logger = logging.getLogger("cohere_asr")
logging.basicConfig(level=logging.INFO)
lock = threading.Lock()


@asynccontextmanager
async def lifespan(app: FastAPI):
    torch.set_num_threads(4)
    if not torch.cuda.is_available():
        raise RuntimeError("Cohere ASR requires a CUDA GPU")
    app.state.processor = AutoProcessor.from_pretrained(MODEL_PATH, local_files_only=True)
    app.state.model = AutoModelForSpeechSeq2Seq.from_pretrained(
        MODEL_PATH, local_files_only=True, dtype=torch.bfloat16,
    ).to("cuda").eval()
    # Warm the model before the listening socket becomes ready.
    transcribe(app, np.zeros(16000, dtype=np.float32))
    logger.info("Ready model=%s cuda_allocated_mb=%d", MODEL_ID, torch.cuda.memory_allocated() // 2**20)
    yield


app = FastAPI(lifespan=lifespan, docs_url=None, redoc_url=None)


def transcribe(app: FastAPI, audio: np.ndarray) -> str:
    with lock, torch.inference_mode():
        model, processor = app.state.model, app.state.processor
        inputs = processor.apply_transcription_request(audio, language="vi").to(model.device, dtype=model.dtype)
        outputs = model.generate(**inputs, max_new_tokens=128)
        return processor.decode(outputs, skip_special_tokens=True, audio_chunk_index=inputs["audio_chunk_index"])[0].strip()


@app.get("/health")
def health():
    return {"ok": True, "model": MODEL_ID, "language": "vi", "cuda_allocated_mb": torch.cuda.memory_allocated() // 2**20}


@app.post("/transcribe")
async def recognize(request: Request):
    data = bytearray()
    async for chunk in request.stream():
        data.extend(chunk)
        if len(data) > 1024 * 1024:
            raise HTTPException(413, "Maximum WAV size is 1 MiB")
    try:
        with wave.open(io.BytesIO(data)) as wav:
            if wav.getnchannels() != 1 or wav.getframerate() != 16000 or wav.getsampwidth() != 2 or wav.getcomptype() != "NONE":
                raise ValueError("Expected 16 kHz mono PCM16 WAV")
            if not 0 < wav.getnframes() <= 16000 * 30:
                raise ValueError("Expected 0-30 seconds of audio")
            audio = np.frombuffer(wav.readframes(wav.getnframes()), dtype="<i2").astype(np.float32) / 32768.0
    except (wave.Error, EOFError, ValueError) as exc:
        raise HTTPException(400, str(exc)) from exc
    started = time.perf_counter()
    text = await run_in_threadpool(transcribe, app, audio)
    elapsed = int((time.perf_counter() - started) * 1000)
    logger.info("transcribe audio_ms=%d stt_ms=%d text=%r", len(audio) // 16, elapsed, text)
    return {"text": text, "language": "vi", "stt_ms": elapsed}
