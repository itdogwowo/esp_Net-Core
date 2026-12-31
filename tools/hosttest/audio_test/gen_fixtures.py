#!/usr/bin/env python3
"""Generate self-made WAV fixtures for tools/hosttest/audio_test.

All files are deterministic, generated from sine waves / a fixed sample pattern;
no external audio or copyrighted material is used.  44.1 kHz / 16-bit PCM /
stereo (plus one mono file and deliberately unsupported ones for rejection tests).

Run from the repo root (or anywhere):
    python3 tools/hosttest/audio_test/gen_fixtures.py
"""
from __future__ import annotations

import math
import struct
from pathlib import Path

ROOT = Path(__file__).resolve().parent
DATA = ROOT / "data"
RATE = 44100


def _chunk(tag: bytes, payload: bytes) -> bytes:
    pad = b"\x00" if len(payload) & 1 else b""
    return tag + struct.pack("<I", len(payload)) + payload + pad


def _fmt(tag: int, ch: int, rate: int, bits: int, block_align: int | None = None) -> bytes:
    align = block_align if block_align is not None else ch * (bits // 8)
    byte_rate = rate * align
    return struct.pack("<HHIIHH", tag, ch, rate, byte_rate, align, bits)


def _pcm(frames: list[tuple[int, ...]]) -> bytes:
    out = bytearray()
    for fr in frames:
        for s in fr:
            out += struct.pack("<h", max(-32768, min(32767, int(s))))
    return bytes(out)


def _wav(
    pcm: bytes,
    *,
    fmt: bytes,
    data_size: int | None = None,
    before_fmt: list[tuple[bytes, bytes]] | None = None,
    after_fmt: list[tuple[bytes, bytes]] | None = None,
    riff_size: int | None = None,
) -> bytes:
    body = b""
    for tag, payload in before_fmt or []:
        body += _chunk(tag, payload)
    body += _chunk(b"fmt ", fmt)
    for tag, payload in after_fmt or []:
        body += _chunk(tag, payload)
    declared = len(pcm) if data_size is None else data_size
    body += b"data" + struct.pack("<I", declared) + pcm
    if len(pcm) & 1:
        body += b"\x00"
    if riff_size is None:
        riff_size = 4 + len(body)
    return b"RIFF" + struct.pack("<I", riff_size) + b"WAVE" + body


def _sine(frames: int, amp_l: int, f_l: float, amp_r: int | None = None,
          f_r: float = 0.0, rate: int = RATE) -> list[tuple[int, int]]:
    ar = amp_l if amp_r is None else amp_r
    fr = f_l if amp_r is None else f_r
    out = []
    for i in range(frames):
        t = i / rate
        out.append((
            int(amp_l * math.sin(2.0 * math.pi * f_l * t)),
            int(ar * math.sin(2.0 * math.pi * fr * t)),
        ))
    return out


def _mono(frames: int, amp: int, f: float, rate: int = RATE) -> list[tuple[int]]:
    return [(int(amp * math.sin(2.0 * math.pi * f * i / rate)),) for i in range(frames)]


def write(name: str, data: bytes) -> None:
    p = DATA / name
    p.parent.mkdir(parents=True, exist_ok=True)
    p.write_bytes(data)
    print(f"{p.relative_to(ROOT)}  {len(data)} B")


PATTERN = [
    (32767, 32767),
    (-32768, -32768),
    (16000, 16000),
    (-16000, -16000),
    (12000, -12000),
    (-12000, 12000),
    (1, -1),
    (0, 0),
]


def main() -> None:
    DATA.mkdir(parents=True, exist_ok=True)

    # ── valid 44.1k/16-bit stereo fixtures ─────────────────────────────
    # L = 440 Hz amp 12000, R = 660 Hz amp 8000, 1.0 s (44100 frames).
    write("tone_lr_1s.wav", _wav(_pcm(_sine(44100, 12000, 440.0, 8000, 660.0)),
                                fmt=_fmt(1, 2, RATE, 16)))
    # Both channels 220 Hz amp 16000, 0.5 s (22050 frames).
    write("tone_220_500ms.wav", _wav(_pcm(_sine(22050, 16000, 220.0)),
                                    fmt=_fmt(1, 2, RATE, 16)))
    # Mono 330 Hz amp 10000, 0.3 s (13230 frames) → upmix test.
    write("mono_330_300ms.wav", _wav(_pcm(_mono(13230, 10000, 330.0)),
                                    fmt=_fmt(1, 1, RATE, 16)))
    # 0.5 s stereo + odd-sized unknown chunks before/after fmt (pad-byte skip).
    # data_offset = 44 (baseline) + (8+5+1) + (8+5+1) = 72.
    write("tone_list_500ms.wav", _wav(
        _pcm(_sine(22050, 9000, 330.0)),
        fmt=_fmt(1, 2, RATE, 16),
        before_fmt=[(b"LIST", b"INFOx")],
        after_fmt=[(b"JUNK", b"12345")],
    ))
    # Streaming-style data size 0xFFFFFFFF: natural length = bytes to EOF.
    write("tone_stream_200ms.wav", _wav(
        _pcm(_sine(8820, 5000, 550.0)),
        fmt=_fmt(1, 2, RATE, 16),
        data_size=0xFFFFFFFF,
    ))
    # Fixed sample pattern repeated (4410 frames = 5 × 882) for exact volume/limiter tests.
    write("pattern_100ms.wav", _wav(
        _pcm([PATTERN[i % len(PATTERN)] for i in range(4410)]),
        fmt=_fmt(1, 2, RATE, 16),
    ))
    # Valid PCM 16-bit stereo, but 48 kHz → parser OK, runtime must reject RATE.
    write("tone_48k_300ms.wav", _wav(
        _pcm(_sine(14400, 8000, 440.0, 8000, 440.0, rate=48000)),
        fmt=_fmt(1, 2, 48000, 16),
    ))

    # ── truncated data: header declares 1.0 s, file only has 0.25 s ────
    write("truncated_data_1s.wav", _wav(
        _pcm(_sine(11025, 7000, 330.0)),
        fmt=_fmt(1, 2, RATE, 16),
        data_size=44100 * 4,
        riff_size=4 + (8 + 16) + (8 + 44100 * 4),
    ))

    # ── deliberately invalid fixtures ──────────────────────────────────
    write("bad_short.wav", b"RIFF")
    write("bad_not_riff.wav", b"this is not a RIFF/WAVE file at all" * 2)
    write("bad_no_fmt.wav", b"RIFF" + struct.pack("<I", 4 + 8 + 16) + b"WAVE" +
          b"data" + struct.pack("<I", 16) + b"\x00" * 16)
    write("bad_no_data.wav", _wav(b"", fmt=_fmt(1, 2, RATE, 16), data_size=0)[:36])
    write("bad_float.wav", _wav(b"\x00" * 256, fmt=_fmt(3, 2, RATE, 32)))
    write("bad_8bit.wav", _wav(b"\x80" * 200, fmt=_fmt(1, 2, RATE, 8)))
    write("bad_3ch.wav", _wav(b"\x00" * 180, fmt=_fmt(1, 3, RATE, 16)))
    write("bad_fmt_inconsistent.wav", _wav(
        _pcm([(0, 0)] * 16), fmt=_fmt(1, 2, RATE, 16, block_align=2)))


if __name__ == "__main__":
    main()
