#!/usr/bin/env python3
"""make_wiring_guide.py — 產生「單線 half-duplex」接線指引圖（lab）。

輸出：artifacts/wiring-guide.png（gitignored）
用途：用家唔肯定邊個 header pin、點接單線時，直接看圖。
"""
from __future__ import annotations

from pathlib import Path

from PIL import Image, ImageDraw, ImageFont

ROOT = Path(__file__).resolve().parents[3]
OUT = ROOT / "artifacts" / "wiring-guide.png"

W, H = 1560, 1040
BG = (250, 250, 252)
INK = (30, 34, 40)
DIM = (110, 118, 128)
RED = (200, 40, 40)
GREEN = (20, 120, 60)
BLUE = (30, 90, 180)
AMBER = (180, 120, 0)


def font(size: int, bold: bool = False):
    cands = ["C:/Windows/Fonts/msyhbd.ttc" if bold else "C:/Windows/Fonts/msyh.ttc",
             "C:/Windows/Fonts/arialbd.ttf" if bold else "C:/Windows/Fonts/arial.ttf"]
    for c in cands:
        try:
            return ImageFont.truetype(c, size)
        except OSError:
            continue
    return ImageFont.load_default()


def rounded(d: ImageDraw.ImageDraw, box, r=16, fill=(255, 255, 255), outline=INK, width=2):
    d.rounded_rectangle(box, radius=r, fill=fill, outline=outline, width=width)


def main() -> int:
    img = Image.new("RGB", (W, H), BG)
    d = ImageDraw.Draw(img)
    f_title = font(34, True)
    f_sub = font(20)
    f_pin = font(21)
    f_note = font(19)
    f_small = font(17)

    d.text((50, 30), "單線 half-duplex 接線指引（firmware open-drain 模式）", font=f_title, fill=INK)
    d.text((52, 78), "每塊板只需 IO1（header pin 6）一支腳 → 三塊 IO1 並埋同一條線＋共地。"
                     "唔需要 AO3400／diode。", font=f_sub, fill=DIM)

    # ── 兩塊板 ──
    def board(x, y, w, h, title, side):
        rounded(d, (x, y, x + w, y + h), fill=(255, 255, 255))
        d.text((x + 18, y + 12), title, font=font(22, True), fill=INK)
        d.text((x + 18, y + 44), "ESP32-S3 SuperMini（38 pin，2.54mm）", font=f_small, fill=DIM)
        # header strip 靠內側
        strip_w = 210
        sx = x + w - strip_w - 14 if side == "right" else x + 14
        pins = [
            ("1", "5V", False), ("2", "GND", False), ("3", "3V3", False),
            ("4", "TX (GPIO43)", False), ("5", "RX (GPIO44)", False),
            ("6", "IO1  ← 單線", True), ("7", "IO2（有負載，唔好用）", False),
            ("8", "IO3", False), ("9", "IO4", False), ("10", "IO5", False),
        ]
        py = y + 80
        rowh = 46
        rounded(d, (sx, py - 10, sx + strip_w, py - 10 + rowh * len(pins) + 12),
                r=10, fill=(248, 249, 251), outline=(210, 214, 220), width=1)
        for num, name, hot in pins:
            row = (sx + 10, py, sx + strip_w - 10, py + rowh - 10)
            if hot:
                d.rounded_rectangle(row, radius=8, fill=(255, 235, 235), outline=RED, width=3)
            d.text((sx + 18, py + 4), f"pin {num}", font=f_small,
                   fill=RED if hot else DIM)
            d.text((sx + 78, py + 2), name, font=f_pin, fill=RED if hot else INK)
            py += rowh
        rect = (sx, py - 10, sx + strip_w, y + h - 16)
        rounded(d, rect, r=10, fill=(250, 250, 250), outline=(225, 228, 232), width=1)
        d.text((sx + 14, py + 2), "其餘 GPIO 不用接", font=f_small, fill=DIM)
        return sx + strip_w - 6 if side == "right" else sx + 6

    mx = board(70, 130, 520, 640, "Master（cID 0x0001）", "right")
    sx = board(970, 130, 520, 640, "Slave（0x0011 / 0x0012）", "left")

    # ── 單線 ──
    y1 = 130 + 80 + 46 * 5 + 18          # pin 6 的中心附近
    mid_y = y1 + 10
    d.line([(mx, mid_y), (sx, mid_y)], fill=RED, width=6)
    d.ellipse([(mx - 8, mid_y - 8), (mx + 8, mid_y + 8)], fill=RED)
    d.ellipse([(sx - 8, mid_y - 8), (sx + 8, mid_y + 8)], fill=RED)
    label = "1 條線：IO1 ←→ IO1（三塊板就三條都並埋同一點）"
    tw = d.textlength(label, font=font(20, True))
    d.rounded_rectangle(((mx + sx) / 2 - tw / 2 - 14, mid_y + 18, (mx + sx) / 2 + tw / 2 + 14,
                         mid_y + 58), radius=10, fill=(255, 245, 245), outline=RED, width=2)
    d.text(((mx + sx) / 2 - tw / 2, mid_y + 22), label, font=font(20, True), fill=RED)

    # ── 注意事項 ──
    notes = [
        ("供電", "5V／GND 照舊（Slave 由 Master 5V/GND 借電已共地）。", GREEN),
        ("唔好接", "IO2（GPIO2 板上有負載，idle 上唔到 high）／5V／3V3 落 data 線。", RED),
        ("速度", "冇外接電阻：19200（internal ~45kΩ pull-up，已真機 self-echo PASS）。", BLUE),
        ("加速", "加一粒 1k–2.2kΩ 由 bus 去 3V3，可以上 921600（經橋 OTA 亦要呢個速度）。", AMBER),
    ]
    # 兩欄
    col1 = 70
    col2 = 800
    rows = [("① 供電", "5V／GND 照舊（Slave 由 Master 5V/GND 借電已共地）。", GREEN),
            ("② 唔好接", "IO2（板上有負載，idle 上唔到 high）／5V／3V3 落 data。", RED),
            ("③ 速度", "冇電阻：19200。加一粒 1k–2.2kΩ bus→3V3：可上 921600。", AMBER)]
    for i, (tag, text, color) in enumerate(rows):
        x = col1 + (i % 2) * 740
        y = 790 + (i // 2) * 50
        d.text((x, y), tag, font=font(20, True), fill=color)
        d.text((x + 110, y + 2), text, font=f_note, fill=INK)

    # ── AO3400 腳位（如果保留 MOSFET 電路）──
    rounded(d, (70, 895, 1490, 995), r=12, fill=(255, 252, 240), outline=AMBER, width=2)
    d.text((90, 907),
           "如保留 AO3400 電路：SOT-23 腳位 = 1:Gate（接 IO1）／2:Source（接 GND）／3:Drain（接 bus）；"
           "bus 1k 上拉 3V3，firmware 設 invert_tx=1。S/D 接反會令 bus 永遠 ~0.7V。",
           font=f_small, fill=INK)

    OUT.parent.mkdir(parents=True, exist_ok=True)
    img.save(OUT, "PNG")
    print("wrote", OUT)
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
