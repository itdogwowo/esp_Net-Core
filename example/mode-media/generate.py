#!/usr/bin/env python3
"""Generate tiny self-made static-media assets for mode JSON tracks.

Outputs (all deliberately small; no copyrighted material):
  pixel/show.bin        8x8 RGBW raw frames, 4 bytes/px, no header
  video/demo.avi        MJPEG AVI, 160x120 @ 10 fps, 8 frames
  audio/tone.wav        44.1 kHz / 16-bit / stereo, 1.0 s
  modes/media_demo.json complete mode with pixel/video/audio tracks

The AVI generator needs Pillow for JPEG encoding; the rest uses stdlib.
Run from the repository root:
    python example/mode-media/generate.py
"""
from __future__ import annotations

import math
import struct
import wave
from pathlib import Path

from PIL import Image, ImageDraw


ROOT = Path(__file__).resolve().parent
W, H = 8, 8
PIXEL_FRAMES = 32
VIDEO_FPS = 10
VIDEO_FRAMES = 8
AUDIO_RATE = 44100
AUDIO_SECONDS = 1.0


def _fourcc(s: str) -> bytes:
    assert len(s) == 4
    return s.encode("ascii")


def _chunk(tag: bytes, payload: bytes) -> bytes:
    pad = b"\x00" if len(payload) & 1 else b""
    return tag + struct.pack("<I", len(payload)) + payload + pad


def _list(kind: bytes, payload: bytes) -> bytes:
    return _chunk(b"LIST", kind + payload)


def make_pixel() -> None:
    """32 frames of a moving RGBW dot; each frame is 64 px * 4 B = 256 B."""
    out = bytearray()
    for f in range(PIXEL_FRAMES):
        frame = bytearray(W * H * 4)
        x = f % W
        y = (f // W) % H
        # A little diagonal trail so every frame is visibly different.
        for k in range(3):
            px = ((x - k) % W) + ((y - k) % H) * W
            gain = (255, 180, 90)[k]
            frame[px * 4 + 0] = gain if k == 0 else 0
            frame[px * 4 + 1] = gain if k == 1 else 0
            frame[px * 4 + 2] = gain if k == 2 else 0
            frame[px * 4 + 3] = 0
        out += frame
    p = ROOT / "pixel" / "show.bin"
    p.parent.mkdir(parents=True, exist_ok=True)
    p.write_bytes(out)


def _jpeg_at(i: int) -> bytes:
    from io import BytesIO

    im = Image.new("RGB", (160, 120), (8, 10, 18))
    d = ImageDraw.Draw(im)
    # Three color bars plus a moving white marker / frame counter.
    for k, col in enumerate(((220, 60, 60), (60, 200, 90), (60, 120, 230))):
        d.rectangle((k * 53 + 2, 18, k * 53 + 50, 100), fill=col)
    d.rectangle((8 + (i * 16) % 140, 104, 28 + (i * 16) % 140, 114), fill=(255, 236, 180))
    d.text((8, 4), f"MODE MEDIA  {i} / {VIDEO_FRAMES - 1}", fill=(240, 240, 240))
    buf = BytesIO()
    im.save(buf, format="JPEG", quality=82)
    return buf.getvalue()


def make_video() -> None:
    """Minimal RIFF/AVI with one vids/MJPG stream; parser only needs hdrl+movi."""
    jpegs = [_jpeg_at(i) for i in range(VIDEO_FRAMES)]
    frame_us = 1_000_000 // VIDEO_FPS
    max_chunk = max(len(j) for j in jpegs)

    avih = struct.pack(
        "<IIIIIIIIII4I",
        frame_us,                 # dwMicroSecPerFrame
        max_chunk * VIDEO_FPS,    # dwMaxBytesPerSec (approx)
        0,                        # dwPaddingGranularity
        0x10,                     # dwFlags: AVIF_HASINDEX (not required by parser)
        VIDEO_FRAMES,             # dwTotalFrames
        0, 1,                     # dwInitialFrames, dwStreams
        max_chunk,                # dwSuggestedBufferSize
        160, 120,                 # dwWidth, dwHeight
        0, 0, 0, 0,
    )
    strh = struct.pack(
        "<4s4sIHHIIIIIIIIhhhh",
        b"vids", b"MJPG",
        0, 0, 0,                  # flags, priority, language
        0, 1, VIDEO_FPS, 0,       # initialFrames, scale, rate, start
        VIDEO_FRAMES, max_chunk, 0xFFFFFFFF, 0,
        0, 0, 160, 120,
    )
    strf = struct.pack(
        "<IiiHH4sIiiII",
        40, 160, 120, 1, 24, b"MJPG", 160 * 120 * 3, 0, 0, 0, 0,
    )
    hdrl = _list(b"hdrl", _chunk(b"avih", avih) + _list(b"strl", _chunk(b"strh", strh) + _chunk(b"strf", strf)))
    movi_body = b"".join(_chunk(b"00dc", j) for j in jpegs)
    movi = _list(b"movi", movi_body)
    riff = b"RIFF" + struct.pack("<I", 4 + len(hdrl) + len(movi)) + b"AVI " + hdrl + movi
    p = ROOT / "video" / "demo.avi"
    p.parent.mkdir(parents=True, exist_ok=True)
    p.write_bytes(riff)


def make_audio() -> None:
    """1 s stereo 16-bit 44.1 kHz tone with a short gap (easy to verify)."""
    n = int(AUDIO_RATE * AUDIO_SECONDS)
    p = ROOT / "audio" / "tone.wav"
    p.parent.mkdir(parents=True, exist_ok=True)
    with wave.open(str(p), "wb") as w:
        w.setnchannels(2)
        w.setsampwidth(2)
        w.setframerate(AUDIO_RATE)
        data = bytearray()
        for i in range(n):
            t = i / AUDIO_RATE
            # 440 Hz for the first 0.35 s, 660 Hz for the rest, with 20 ms fades.
            f = 440.0 if t < 0.35 else 660.0
            env = min(1.0, i / (AUDIO_RATE * 0.02), (n - 1 - i) / (AUDIO_RATE * 0.02))
            env = max(0.0, min(1.0, env))
            s = int(12000 * env * math.sin(2 * math.pi * f * t))
            data += struct.pack("<hh", s, s)
        w.writeframes(data)


def make_mode() -> None:
    mode = """{
  "version": 1,
  "id": 73,
  "name": "media_demo",
  "index": 73,
  "pixel": {
    "tracks": [
      { "file": "/sd/media/show.bin", "start_frame": 2, "delay_frames": 0, "frames": 30 }
    ]
  },
  "video": {
    "tracks": [
      { "file": "/sd/media/demo.avi", "start_frame": 1, "delay_frames": 2, "frames": 30 }
    ]
  },
  "audio": {
    "tracks": [
      { "file": "/sd/audio/tone.wav", "start_frame": 4410, "delay_frames": 2, "frames": 30, "volume": 80 }
    ],
    "limit": 80
  },
  "maxF": 32,
  "play_loop": 1,
  "play_count": 1,
  "play_interval": 0
}
"""
    p = ROOT / "modes" / "media_demo.json"
    p.parent.mkdir(parents=True, exist_ok=True)
    p.write_text(mode, encoding="utf-8")


def main() -> None:
    make_pixel()
    make_video()
    make_audio()
    make_mode()
    for p in sorted(ROOT.rglob("*")):
        if p.is_file() and p.parent != ROOT:
            print(f"{p.relative_to(ROOT)}  {p.stat().st_size} B")


if __name__ == "__main__":
    main()
