#!/usr/bin/env python3
"""LVGL 二進位字型（`lv_font_conv --format bin --no-compress`）解析器。

為什麼要自己解 `.bin`，而唔用系統字型？
------------------------------------------------------------
UI 版面嘅成敗係「同真機同一份字型」：同一個中文字串喺裝置上係幾 px 寬、
line height 幾多，決定 label 會唔會爆框。系統字型嘅 advance 同
`lv_font_conv` 產物唔一樣（實測差 1–2 px，累積起嚟成列都會偏）。
⇒ 直接讀 `firmware/components/ui/lvgl/fonts/*.bin`，量度／繪製同真機同一份數據。

格式（`lv_font_conv` lib/font/table_*.js，format version 1）：
    head(48 B) → cmap → loca → glyf（本專案冇 kern）
    head: u32 size / 'head' / version / tables / size / ascent / descent / … / bpp …

移植自 `mp_LVGL/lvgl-console-ui/host/font.js`（行為 1:1；註解保留「為什麼」）。
只支援不壓縮（compressionId == 0）；遇到壓縮字型**明示報錯**，唔好靜默畫亂碼。

提供：
    BinFont(path)               解析
    font.line_height            行高（ascent - descent；zh 16 = 19）
    font.has_char(ch) / glyph_id(cp)  用 LVGL 9.6 第一個覆蓋 cmap 表嘅 lookup 語義
    font.shadowed                cmap union 有、但 LVGL lookup 會返 0 嘅碼點（方格根因）
    font.measure(text)          寬度（含缺字 placeholder）
    font.draw(pil_image, text, x, y, color, opa=255, letter_space=0)
    font.missing                用過但缺 glyph 嘅碼點 set

冇 Pillow 都可以 import（draw 才需要）；`measure` 只靠解析結果。
"""
from __future__ import annotations

import struct
from pathlib import Path

TAG_HEAD = 0x68656164  # 'head'
TAG_CMAP = 0x636D6170  # 'cmap'
TAG_LOCA = 0x6C6F6361  # 'loca'
TAG_GLYF = 0x676C7966  # 'glyf'

SUB_FORMAT_0 = 0
SUB_FORMAT_SPARSE = 1
SUB_FORMAT_0_TINY = 2
SUB_FORMAT_SPARSE_TINY = 3


def align4(n: int) -> int:
    return (n + 3) & ~3


class BitReader:
    """大端位元讀取器（`lv_font_conv` 用 bit-buffer，big-endian／MSB first）。"""

    def __init__(self, data: bytes, byte_offset: int):
        self.data = data
        self.pos = byte_offset * 8

    def bits(self, n: int) -> int:
        v = 0
        for _ in range(n):
            i = self.pos >> 3
            if i >= len(self.data):
                raise ValueError(f"字型資料截斷（bit {self.pos}）")
            bit = (self.data[i] >> (7 - (self.pos & 7))) & 1
            v = (v << 1) | bit
            self.pos += 1
        return v

    def sbits(self, n: int) -> int:
        v = self.bits(n)
        sign = 1 << (n - 1)
        return v - (sign << 1) if v & sign else v


class Glyph:
    __slots__ = ("gid", "adv", "ofs_x", "ofs_y", "w", "h", "pixels")

    def __init__(self, gid, adv, ofs_x, ofs_y, w, h, pixels):
        self.gid = gid
        self.adv = adv
        self.ofs_x = ofs_x
        self.ofs_y = ofs_y
        self.w = w
        self.h = h
        self.pixels = pixels  # bytes（0..255 alpha），w*h；w/h == 0 時 None


class BinFont:
    """一顆 LVGL `.bin` 字型：cmap／loca／glyf 三張表＋量度＋繪製。"""

    def __init__(self, path: str | Path, name: str | None = None):
        self.path = Path(path)
        self.name = name or self.path.name
        self.bytes = self.path.read_bytes()
        b = self.bytes

        def u8(o):
            return b[o]

        def u16(o):
            return struct.unpack_from("<H", b, o)[0]

        def i16(o):
            return struct.unpack_from("<h", b, o)[0]

        def u32(o):
            return struct.unpack_from("<I", b, o)[0]

        def tag_at(o):
            return (b[o] << 24) | (b[o + 1] << 16) | (b[o + 2] << 8) | b[o + 3]

        self._u8, self._u16, self._i16, self._u32 = u8, u16, i16, u32

        if u32(0) != align4(u32(0)):
            raise ValueError(f"{self.name}: head size 不是 4 對齊")
        if tag_at(4) != TAG_HEAD:
            raise ValueError(f"{self.name}: 開頭不是 head table")

        self.version = u32(8)
        self.tables = u16(12)
        self.size = u16(14)
        self.ascent = u16(16)          # 寫入時是 UInt16；讀回視為正值
        self.descent = i16(18)
        self.typo_ascent = u16(20)
        self.typo_descent = i16(22)
        self.typo_line_gap = u16(24)
        self.min_y = i16(26)
        self.max_y = i16(28)
        self.default_advance = u16(30)
        self.kerning_scale = u16(32) / 16  # FP12.4
        self.index_to_loc_format = b[34]
        self.glyph_id_format = b[35]
        self.advance_width_format = b[36]
        self.bpp = b[37]
        self.xy_bits = b[38]
        self.wh_bits = b[39]
        self.advance_width_bits = b[40]
        self.compression_id = b[41]
        self.subpixels_mode = b[42]
        self.underline_position = i16(44)
        self.underline_thickness = u16(46)

        if self.compression_id != 0:
            raise ValueError(
                f"{self.name}: 壓縮字型(compression={self.compression_id})不支援；"
                "請用 lv_font_conv --no-compress 重新產生"
            )

        self.monospace = self.default_advance > 0
        # LVGL 的 line_height：ascent 到 descent 的整條行高。
        # 真機 zh_hant_16：ascent=15 / descent=-4 ⇒ 19 px。
        self.line_height = self.ascent - self.descent

        self._code_to_gid: dict[int, int] = {}
        # LVGL 9.6 `get_glyph_dsc_id()` 的 lookup 語義（見 lv_font_fmt_txt.c）：
        # 由第一張 cmap subtable 開始搵，第一個「range 覆蓋到」的表就係唯一候選；
        # 喺嗰張表 bsearch 唔到就 return 0，**唔會再試後面嘅表**。
        # 所以「union 所有 cmap 表有呢個字」≠ 真機畫得到（cmap 遮蔽）。
        self._cmap_subs: list[dict[str, int]] = []
        self._lvgL_gid: dict[int, int] = {}
        self.shadowed: set[int] = set()
        self._glyphs: list[Glyph | None] = []
        self.missing: set[int] = set()

        cmap_off = self._find_table(TAG_CMAP, 48)
        self._read_cmap(cmap_off)
        loca_off = self._find_table(TAG_LOCA, cmap_off + align4(u32(cmap_off)))
        glyf_off = self._find_table(TAG_GLYF, loca_off + align4(u32(loca_off)))
        self._read_glyphs(loca_off, glyf_off)

    # ───────────── 基本讀取 ─────────────

    def _find_table(self, tag: int, start: int) -> int:
        """由 start 起找下一個 table（格式：u32 size, 4 B tag, payload）。"""
        o = start
        b = self.bytes
        while o < len(b) - 8:
            size = self._u32(o)
            if size == 0:
                break
            if ((b[o + 4] << 24) | (b[o + 5] << 16) | (b[o + 6] << 8) | b[o + 7]) == tag:
                return o
            o += align4(size)
        raise ValueError(f"{self.name}: 找不到 table 0x{tag:08x}")

    # ───────────── cmap ─────────────

    def _read_cmap(self, off: int) -> None:
        u8, u16, u32 = self._u8, self._u16, self._u32
        count = u32(off + 8)
        subs = off + 12
        for i in range(count):
            h = subs + i * 16
            data_off = off + u32(h)
            range_start = u32(h + 4)
            range_len = u16(h + 8)
            gid_start = u16(h + 10)
            total = u16(h + 12)
            fmt = u8(h + 14)
            sub = {
                "fmt": fmt,
                "data_off": data_off,
                "range_start": range_start,
                "range_len": range_len,
                "gid_start": gid_start,
                "total": total,
            }
            if fmt == SUB_FORMAT_SPARSE:
                sub["codes"] = [
                    u16(data_off + k * 2) for k in range(total)
                ]
                sub["gids"] = [
                    u16(data_off + total * 2 + k * 2) for k in range(total)
                ]
            elif fmt == SUB_FORMAT_SPARSE_TINY:
                sub["codes"] = [
                    u16(data_off + k * 2) for k in range(total)
                ]
            self._cmap_subs.append(sub)

            if fmt == SUB_FORMAT_0_TINY:
                # 連續碼點，glyph id 由 gidStart 起連續遞增；冇 data。
                for k in range(range_len):
                    self._code_to_gid[range_start + k] = gid_start + k
            elif fmt == SUB_FORMAT_0:
                # 連續碼點 + 每點 1 byte 的 id delta。
                for k in range(range_len):
                    delta = u8(data_off + k)
                    # LVGL：delta==0 只有 range_start 本身有效（其余當缺字）。
                    if delta != 0 or k == 0:
                        self._code_to_gid[range_start + k] = gid_start + delta
            elif fmt == SUB_FORMAT_SPARSE_TINY:
                # 離散碼點：只存 code delta，id 依 index 遞增。
                for k in range(total):
                    code = range_start + u16(data_off + k * 2)
                    self._code_to_gid[code] = gid_start + k
            elif fmt == SUB_FORMAT_SPARSE:
                # 離散碼點：code delta 與 id delta 各一段。
                codes_at = data_off
                ids_at = data_off + total * 2
                for k in range(total):
                    code = range_start + u16(codes_at + k * 2)
                    gid = gid_start + u16(ids_at + k * 2)
                    self._code_to_gid[code] = gid
            else:
                raise ValueError(f"{self.name}: 未知 cmap subtable type {fmt}")

        self.glyph_count = max(self._code_to_gid.values(), default=0) + 1
        self._build_lvgl_cmap()

    def _lvgl_gid_of(self, codepoint: int) -> int:
        """照 LVGL 9.6 get_glyph_dsc_id() 嘅規則搵 glyph id（第一個覆蓋到嘅表）。"""
        for s in self._cmap_subs:
            rcp = codepoint - s["range_start"]
            if rcp < 0 or rcp >= s["range_len"]:
                continue
            fmt = s["fmt"]
            if fmt == SUB_FORMAT_0_TINY:
                return s["gid_start"] + rcp
            if fmt == SUB_FORMAT_0:
                delta = self.bytes[s["data_off"] + rcp]
                if delta == 0 and codepoint != s["range_start"]:
                    continue          # LVGL 會試下一張表（只有 FORMAT0_FULL 咁做）
                return s["gid_start"] + delta
            if fmt == SUB_FORMAT_SPARSE_TINY:
                codes = s.get("codes", [])
                try:
                    return s["gid_start"] + codes.index(rcp)
                except ValueError:
                    return 0          # 覆蓋到但 list 冇 → LVGL 立即 return 0
            if fmt == SUB_FORMAT_SPARSE:
                codes = s.get("codes", [])
                try:
                    idx = codes.index(rcp)
                except ValueError:
                    return 0          # 同上：唔會試後面嘅表
                return s["gid_start"] + s["gids"][idx]
        return 0

    def _build_lvgl_cmap(self) -> None:
        for cp in sorted(self._code_to_gid):
            gid = self._lvgl_gid_of(cp)
            if gid != 0:
                self._lvgL_gid[cp] = gid
            if gid == 0 or gid != self._code_to_gid[cp]:
                # cmap union 有、但 LVGL 第一個覆蓋表搵唔到（或被前面表搶咗）
                self.shadowed.add(cp)

    # ───────────── loca + glyf ─────────────

    def _read_glyphs(self, loca_off: int, glyf_off: int) -> None:
        u16, u32 = self._u16, self._u32
        count = u32(loca_off + 8)  # 含保留 id 0
        base = loca_off + 12
        offsets = [
            (u16(base + i * 2) if self.index_to_loc_format == 0 else u32(base + i * 4))
            for i in range(count)
        ]
        self.glyph_count = count

        # ⚠ 兩種格式都存「原始 byte offset」，唔係 OpenType 慣例嘅 offset/2。
        #   一開始照 OpenType 乘 2，整個 glyf 讀錯位（icons 字型現場踩過）。
        n_bits_adv = 0 if self.monospace else self.advance_width_bits
        self._glyphs = [None] * count
        for gid in range(1, count):
            at = glyf_off + offsets[gid]
            r = BitReader(self.bytes, at)
            adv = self.default_advance if self.monospace else r.bits(n_bits_adv)
            # advanceWidthFormat=1 → FP4（1/16 px）。例：zh_hant_12 每字 192 = 12 px；
            # 本檔對外（measure／draw）全部用 px，所以喺呢度除 16。zh_hant_16 係
            # format 0（直接 px），唔受影響。
            if self.advance_width_format == 1:
                adv /= 16
            x = r.sbits(self.xy_bits)
            y = r.sbits(self.xy_bits)
            w = r.bits(self.wh_bits)
            h = r.bits(self.wh_bits)

            # ofs_y：glyph 頂端到「行頂」的距離。
            # `.bin` 的 y 係 baseline 向上量嘅字形底邊：
            #   head.min_y / max_y = 所有 glyph 的 min(y) / max(y+h)（zh = -4 / 15）
            #   'A' 的 y=0 代表貼齊 baseline。
            # ⇒ 頂端 = baseline + y + h ⇒ ofs_y = ascent - y - h。
            # （寫成 ascent - y 會令每個字下沉 12–15 px，整頁文字沉出框外。）
            ofs_y = self.ascent - y - h

            pixels = None
            if w > 0 and h > 0:
                maxv = (1 << self.bpp) - 1
                pixels = bytearray(w * h)
                for p in range(w * h):
                    v = r.bits(self.bpp)
                    pixels[p] = (v * 255) // maxv
            self._glyphs[gid] = Glyph(gid, adv, x, ofs_y, w, h, pixels)

    # ───────────── 查詢 ─────────────

    def glyph_id(self, codepoint: int) -> int:
        return self._lvgL_gid.get(codepoint, 0)

    def has_char(self, ch: str) -> bool:
        return self.glyph_id(ord(ch)) != 0

    def glyph(self, codepoint: int) -> Glyph | None:
        gid = self._glyph_id_safe(codepoint)
        return self._glyphs[gid] if 0 <= gid < len(self._glyphs) else None

    def _glyph_id_safe(self, codepoint: int) -> int:
        gid = self.glyph_id(codepoint)
        if gid >= len(self._glyphs):
            return 0
        return gid

    def _placeholder(self) -> tuple[int, int]:
        """LVGL 缺字替代方塊：line_height/2 邊長、advance = box + 2。"""
        box = max(4, self.line_height // 2)
        return box, box + 2

    def measure(self, text: str) -> int:
        """量測寬度（LVGL label size_to_content 用的就是這個）。"""
        w = 0
        for ch in text:
            cp = ord(ch)
            g = self.glyph(cp)
            if g is not None and g.gid != 0:
                w += g.adv
            elif cp == 9:  # tab 近似
                w += self.size * 2
            else:
                self.missing.add(cp)
                w += self._placeholder()[1]
        return w

    def advance_of(self, ch: str) -> int:
        g = self.glyph(ord(ch))
        return g.adv if g is not None and g.gid != 0 else 0

    # ───────────── 繪製（Pillow） ─────────────

    def draw(self, img, text: str, x: int, y: int, color: tuple[int, int, int],
             opa: int = 255, letter_space: int = 0) -> None:
        """喺 Pillow RGBA image 上畫一行字；x,y = 文字框左上角（行頂）。"""
        if not text or opa <= 0:
            return
        try:
            from PIL import Image
        except ImportError as e:  # pragma: no cover - 環境問題
            raise SystemExit(
                "繪製字型需要 Pillow（pip install pillow）；量度／驗證唔需要。"
            ) from e

        pen_x = 0
        for ch in text:
            cp = ord(ch)
            g = self.glyph(cp)
            if g is None or g.gid == 0:
                if cp not in (9, 10):
                    self.missing.add(cp)
                    box, adv = self._placeholder()
                    # 同 LVGL 一樣畫一個 1px 方框（視覺上即刻見到缺字）。
                    _rect_outline(img, x + pen_x, y + 3, box, box, color, opa)
                    pen_x += adv + letter_space
                continue
            if g.pixels:
                mask = Image.frombytes("L", (g.w, g.h), bytes(g.pixels))
                if opa < 255:
                    mask = mask.point(lambda v: v * opa // 255)
                layer = Image.new("RGBA", (g.w, g.h), (*color, 0))
                layer.putalpha(mask)
                img.alpha_composite(layer, (x + pen_x + g.ofs_x, y + g.ofs_y))
            pen_x += g.adv + letter_space


def _rect_outline(img, x, y, w, h, color, opa):
    """畫 1px 空心方框（alpha blend；超出畫布自動裁切）。"""
    from PIL import Image, ImageDraw

    layer = Image.new("RGBA", (w, h), (0, 0, 0, 0))
    d = ImageDraw.Draw(layer)
    d.rectangle([0, 0, w - 1, h - 1], outline=(*color, opa), width=1)
    img.alpha_composite(layer, (x, y))


def load(path: str | Path) -> BinFont:
    return BinFont(path)


if __name__ == "__main__":  # 手動檢查用：python3 tools/ui_fontbin.py firmware/components/ui/lvgl/fonts/zh_hant_16.bin 設定
    import sys

    f = BinFont(sys.argv[1])
    text = sys.argv[2] if len(sys.argv) > 2 else "設定"
    print(
        f"{f.name}: {f.size}px lineH={f.line_height} ascent={f.ascent} descent={f.descent} "
        f"bpp={f.bpp} glyphs={f.glyph_count} cmap={len(f._code_to_gid)} "
        f"usable={len(f._lvgL_gid)} shadowed={''.join(chr(c) for c in sorted(f.shadowed))}"
    )
    print(f"measure({text!r}) = {f.measure(text)} px; missing={sorted(f.missing)}")
