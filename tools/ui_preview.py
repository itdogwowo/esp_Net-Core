#!/usr/bin/env python3
"""UI 設計預覽器：`firmware/components/ui/lvgl/` JSON spec → PNG（Pillow）。

點解要有預覽器？
    設計↔代碼分離之後，設計檔係唯一真相；但真機未燒之前要睇得到版面。
    呢支工具用**同真機同一份字型**（firmware/components/ui/lvgl/fonts/*.bin、同一個 line height）
    同同一個 320×240 座標系畫一次，所以「爆框／缺字／位置錯」喺設計階段就見到。

同真機嘅差異（明講，唔靜默）：
    · theme 嘅 numXL/numL/numM/numS 係 LVGL 內建 Montserrat，冇 .bin；預覽用
      Pillow 近似字型（寬度可能有 1–2 px 差），呢類字只可以當「大概」。
    · 動畫／滾動／開關嘅 runtime 行為唔畫；只畫靜態一幀。
    · 缺字照 LVGL 行為畫方框（唔會用系統字型偷偷補），並列出碼點。

用法：
    python3 tools/ui_preview.py                          # 全部頁，2×，去 artifacts/ui_preview/
    python3 tools/ui_preview.py --page settings --scale 3
    python3 tools/ui_preview.py --focus wifi_sw          # 畫焦點外框
    python3 tools/ui_preview.py --page settings --out /tmp/ui.png

需要 Pillow；冇裝就 `pip install pillow`（驗證器 ui_spec.py 唔需要）。
"""
from __future__ import annotations

import argparse
import sys
from pathlib import Path

TOOLS = Path(__file__).resolve().parent
ROOT = TOOLS.parent
sys.path.insert(0, str(TOOLS))

from ui_spec import DEFAULT_UI_DIR, UiDesign, parse_color  # noqa: E402

DEFAULT_OUT = ROOT / "artifacts" / "ui_preview"


# ───────────────────────── 節點輔助 ─────────────────────────

def _style(node: dict) -> dict:
    return node.get("style") or {}


def _color(ui: UiDesign, name, default=None):
    if name is None:
        name = default
    if name is None:
        return (0, 0, 0)
    c = parse_color(ui.theme, name)
    if c is None:
        return (0, 0, 0)
    return c


def _text_of(ui: UiDesign, node: dict) -> str:
    """literal text 或 bind（用 bindings.json 的 sample）→ 預覽字串。"""
    if node.get("text") is not None:
        return str(node["text"])
    bind = node.get("bind") or {}
    spec = bind.get("text")
    if spec is None:
        return "—"
    if isinstance(spec, str):
        return _sample(ui, spec)
    if isinstance(spec, dict):
        import re as _re
        args = spec.get("args") or []
        n = 0

        def sub(m):
            nonlocal n
            val = _sample(ui, args[n]) if n < len(args) else "?"
            n += 1
            return val

        return _re.sub(r"%s", sub, spec.get("fmt", ""))
    return "—"


def _sample(ui: UiDesign, binding: str) -> str:
    m = binding.split(":", 1)[-1] if ":" in binding else binding
    key = (ui.bindings.get(m) or {})
    val = key.get("sample", "—")
    if isinstance(val, bool):
        return "ON" if val else "OFF"
    return str(val)


def _checked(ui: UiDesign, node: dict) -> bool:
    bind = (node.get("bind") or {}).get("checked")
    if isinstance(bind, str):
        return bool(ui.bindings.get(bind.split(":", 1)[-1], {}).get("sample", 0))
    return bool(node.get("checked", False))


def _rounded_rect(img, box, radius, fill=None, outline=None, width=1):
    from PIL import Image, ImageDraw

    layer = Image.new("RGBA", (box[2] - box[0], box[3] - box[1]), (0, 0, 0, 0))
    d = ImageDraw.Draw(layer)
    f = None if fill is None else (*fill[:3], fill[3] if len(fill) > 3 else 255)
    o = None if outline is None else (*outline[:3], outline[3] if len(outline) > 3 else 255)
    d.rounded_rectangle([0, 0, layer.width - 1, layer.height - 1], radius=radius,
                        fill=f, outline=o, width=width)
    img.alpha_composite(layer, (box[0], box[1]))


# ───────────────────────── 繪製 ─────────────────────────

def render_node(ui: UiDesign, node: dict, scale: int = 1):
    """回傳 (RGBA image, 寬, 高)；label／icon 尺寸由字型量出。"""
    from PIL import Image

    ntype = node.get("type")
    W = node.get("w")
    H = node.get("h")

    if ntype == "label":
        role = node.get("font", "zh")
        text = _text_of(ui, node)
        color = _color(ui, node.get("color") or _style(node).get("text_color"), "text")
        font = ui.fonts.get(role)
        if font is not None:
            w = W if isinstance(W, int) else font.measure(text)
            h = H if isinstance(H, int) else font.line_height
            w = max(1, w)
            layer = Image.new("RGBA", (w, h), (0, 0, 0, 0))
            font.draw(layer, text, 0, 0, color)
            return layer, w, h
        # theme 字級（Montserrat）→ 近似
        size = (ui.theme.get("fonts") or {}).get(role, 16)
        w = W if isinstance(W, int) else max(1, int(len(text) * size * 0.58))
        h = H if isinstance(H, int) else int(size * 1.3)
        layer = Image.new("RGBA", (w, h), (0, 0, 0, 0))
        _draw_sys_text(layer, text, size, color)
        return layer, w, h

    if ntype == "icon":
        name = node.get("glyph")
        cp = ui.icons.get(name)
        color = _color(ui, node.get("color"), "text2")
        font = ui.fonts.get("icon")
        if cp is None or font is None:
            return Image.new("RGBA", (1, 1)), 1, 1
        ch = chr(cp)
        adv = font.measure(ch)
        layer = Image.new("RGBA", (adv, font.line_height), (0, 0, 0, 0))
        font.draw(layer, ch, 0, 0, color)
        return layer, adv, font.line_height

    if ntype == "switch":
        w, h = int(W or 44), int(H or 24)
        on = _checked(ui, node)
        track = _color(ui, node.get("color") if on else node.get("track", "track"),
                       "primary" if on else "track")
        knob = _color(ui, node.get("knob"), "surface")
        layer = Image.new("RGBA", (w, h), (0, 0, 0, 0))
        _rounded_rect(layer, (0, 0, w, h), h // 2, fill=(*track, 255))
        d = h - 4
        kx = w - d - 2 if on else 2
        from PIL import ImageDraw

        dl = ImageDraw.Draw(layer)
        dl.ellipse([kx, 2, kx + d, 2 + d], fill=(*knob, 255))
        return layer, w, h

    if ntype == "bar":
        w, h = int(W or 100), int(H or 8)
        track = _color(ui, node.get("track"), "track")
        fill = _color(ui, node.get("color"), "primary")
        val = node.get("value", 0)
        layer = Image.new("RGBA", (w, h), (0, 0, 0, 0))
        _rounded_rect(layer, (0, 0, w, h), h // 2, fill=(*track, 255))
        fw = max(0, min(w, int(w * val / 100)))
        if fw:
            _rounded_rect(layer, (0, 0, fw, h), min(h // 2, fw // 2), fill=(*fill, 255))
        return layer, w, h

    if ntype == "arc":
        size = int(W or H or 48)
        width = int(node.get("line_width", 6))
        track = _color(ui, node.get("track"), "track")
        fill = _color(ui, node.get("color"), "primary")
        val = node.get("value", 0)
        from PIL import ImageDraw

        layer = Image.new("RGBA", (size, size), (0, 0, 0, 0))
        d = ImageDraw.Draw(layer)
        box = [width // 2, width // 2, size - 1 - width // 2, size - 1 - width // 2]
        d.arc(box, 0, 360, fill=(*track, 255), width=width)
        d.arc(box, -90, -90 + int(360 * val / 100), fill=(*fill, 255), width=width)
        return layer, size, size

    if ntype == "chart":
        from PIL import ImageDraw
        w, h = int(W or 280), int(H or 100)
        layer = Image.new("RGBA", (w, h), (*_color(ui, "surface"), 255))
        _rounded_rect(layer, (0, 0, w, h), 8, outline=_color(ui, "border"), width=1)
        d = ImageDraw.Draw(layer)
        for i in range(1, 4):
            d.line((6, h * i // 4, w - 6, h * i // 4), fill=(*_color(ui, "border"), 255))
            d.line((w * i // 4, 6, w * i // 4, h - 6), fill=(*_color(ui, "border"), 255))
        pts = []
        import math
        for i in range(24):
            x = 6 + (w - 12) * i / 23
            y = h - 10 - (h - 24) * (0.45 + 0.28 * math.sin(i / 2.2))
            pts.append((x, y))
        d.line(pts, fill=(*_color(ui, "primary"), 255), width=2)
        return layer, w, h

    if ntype == "list":
        from PIL import ImageDraw
        key = node.get("items")
        w = int(W or 296)
        row_h = int(node.get("row_h", 24))
        if key == "ui.pages":
            entries = sorted(
                [(pid, p) for pid, p in ui.pages.items() if pid not in ("home", "launcher")],
                key=lambda x: ((x[1].get("meta") or {}).get("order", 0), x[0]))
            rows = [((p.get("meta") or {}).get("title", pid),
                     (p.get("meta") or {}).get("icon", ""), pid) for pid, p in entries]
        elif key == "pixel.modes":
            rows = [(n, "lightbulb", n) for n in ("Solid", "Breath", "Wave", "Rainbow", "Zone")]
        elif key == "nc4.links":
            rows = [("usb0", "activity", "usb0")]
        elif key == "nc4.routes":
            rows = [(n, "activity", n) for n in ("nctx", "usb0", "outbound")]
        else:
            rows = []
        h = int(H or max(1, len(rows)) * row_h)
        layer = Image.new("RGBA", (w, h), (0, 0, 0, 0))
        d = ImageDraw.Draw(layer)
        for i, (title, icon_name, _pid) in enumerate(rows):
            y = i * row_h
            _rounded_rect(layer, (0, y, w, y + row_h - 2), 3,
                          fill=(*_color(ui, "surface"), 255),
                          outline=_color(ui, "border"), width=1)
            cp = ui.icons.get(icon_name)
            f_icon = ui.fonts.get("icon")
            if cp and f_icon:
                f_icon.draw(layer, chr(cp), 8, y + (row_h - 18) // 2,
                            _color(ui, "text2"))
            f_zh = ui.fonts.get("zh")
            if f_zh:
                f_zh.draw(layer, str(title), 32, y + (row_h - 19) // 2,
                          _color(ui, "text"))
        return layer, w, h

    if ntype == "slider":
        from PIL import ImageDraw
        w, h = int(W or 160), int(H or 16)
        track = _color(ui, node.get("track"), (0xDA, 0xDC, 0xE0))
        fill = _color(ui, node.get("color"), _color(ui, "primary"))
        knob = _color(ui, node.get("knob"), _color(ui, "primary"))
        val = 50
        spec = (node.get("bind") or {}).get("value")
        if isinstance(spec, str) and spec.startswith("state:"):
            sample = _sample(ui, spec[6:])
            try:
                val = max(0, min(100, int(str(sample).strip("%"))))
            except ValueError:
                val = 50
        r = h // 2
        layer = Image.new("RGBA", (w, h), (0, 0, 0, 0))
        d = ImageDraw.Draw(layer)
        _rounded_rect(layer, (0, 0, w, h), r, fill=(*track, 255))
        kx = int((val / 100) * (w - h))
        _rounded_rect(layer, (0, 0, kx + h, h), r, fill=(*fill, 255))
        d.ellipse((kx, 0, kx + h - 1, h - 1), fill=(*knob, 255))
        return layer, w, h

    if ntype == "button":
        w, h = int(W or 80), int(H or 32)
        kind = node.get("kind", "primary")
        rv = node.get("radius", (ui.theme.get("radii") or {}).get("button", 8))
        if isinstance(rv, str):
            rv = (ui.theme.get("radii") or {}).get(rv, 8)
        radius = int(rv)
        text = _text_of(ui, node)
        if kind == "primary":
            bg, fg = _color(ui, "primary"), (255, 255, 255)
        elif kind == "danger":
            bg, fg = _color(ui, "danger_bg"), _color(ui, "danger")
        elif kind == "secondary":
            bg, fg = _color(ui, "surface"), _color(ui, "text2")
        else:
            bg, fg = _color(ui, kind), (255, 255, 255)
        layer = Image.new("RGBA", (w, h), (0, 0, 0, 0))
        _rounded_rect(layer, (0, 0, w, h), radius, fill=(*bg, 255), outline=_color(ui, "border"),
                      width=1 if kind == "secondary" else 0)
        font = ui.fonts.get(node.get("font", "zh"))
        tw = font.measure(text) if font else len(text) * 8
        if font:
            font.draw(layer, text, max(0, (w - tw) // 2), max(0, (h - font.line_height) // 2), fg)
        return layer, w, h

    # 預設：容器（obj）
    w, h = int(W or 10), int(H or 10)
    st = _style(node)
    bg = _color(ui, st.get("bg"), None)
    opa = int(st.get("opa", 255)) if isinstance(st.get("opa", 255), int) else 255
    radius = st.get("radius", 0)
    radius = radius if isinstance(radius, int) else (ui.theme.get("radii") or {}).get(radius, 0)
    border = st.get("border", 0) if isinstance(st.get("border", 0), int) else 0
    border_color = _color(ui, st.get("border_color"), "border")
    layer = Image.new("RGBA", (w, h), (0, 0, 0, 0))
    if bg is not None:
        _rounded_rect(layer, (0, 0, w, h), int(radius), fill=(*bg, max(0, min(255, opa))))
    if border > 0:
        _rounded_rect(layer, (0, 0, w, h), int(radius), outline=(*border_color, 255), width=border)
    for child in node.get("children") or []:
        sub, cw, chh = render_node(ui, child, scale)
        cx = int(child.get("x", 0))
        cy = int(child.get("y", 0))
        # 超出父容器就裁（LVGL 預設 clip）
        if cx < 0 or cy < 0 or cx + cw > w or cy + chh > h:
            sub = _crop_to(sub, cx, cy, w, h)
            cx, cy = max(0, cx), max(0, cy)
        layer.alpha_composite(sub, (cx, cy))
    return layer, w, h


def _crop_to(sub, cx, cy, pw, ph):
    """把超出父容器的子圖裁到父區域（保持座標相對）。"""
    from PIL import Image

    x0, y0 = max(0, -cx), max(0, -cy)
    x1, y1 = min(sub.width, pw - cx), min(sub.height, ph - cy)
    if x1 <= x0 or y1 <= y0:
        return Image.new("RGBA", (1, 1), (0, 0, 0, 0))
    out = sub.crop((x0, y0, x1, y1))
    pad_l, pad_t = max(0, cx), max(0, cy)
    if pad_l or pad_t:
        canvas = Image.new("RGBA", (x1 - x0 + pad_l, y1 - y0 + pad_t), (0, 0, 0, 0))
        canvas.alpha_composite(out, (pad_l, pad_t))
        return canvas.crop((pad_l, pad_t, pad_l + (x1 - x0), pad_t + (y1 - y0)))
    return out


def _draw_sys_text(img, text, size, color):
    from PIL import ImageDraw, ImageFont

    d = ImageDraw.Draw(img)
    try:
        font = ImageFont.load_default(size=size)
    except TypeError:  # 舊 Pillow
        font = ImageFont.load_default()
    d.text((0, 0), text, font=font, fill=(*color, 255))


def find_bbox(root: dict, target_id: str, ox: int = 0, oy: int = 0):
    """在 widget 樹找 id 的絕對 bbox（x,y,w,h）。"""
    w = root.get("w")
    h = root.get("h")
    if root.get("id") == target_id and isinstance(w, int) and isinstance(h, int):
        return ox, oy, w, h
    for child in root.get("children") or []:
        r = find_bbox(child, target_id, ox + int(child.get("x", 0)), oy + int(child.get("y", 0)))
        if r:
            return r
    return None


def render_page(ui: UiDesign, page: dict, focus: str | None = None):
    from PIL import Image, ImageDraw

    disp = ui.project.get("display") or {}
    W, H = int(disp.get("w", 320)), int(disp.get("h", 240))
    root = page["root"]
    bg = _color(ui, _style(root).get("bg"), "bg")
    img = Image.new("RGBA", (W, H), (*bg, 255))
    for child in root.get("children") or []:
        sub, cw, chh = render_node(ui, child)
        cx, cy = int(child.get("x", 0)), int(child.get("y", 0))
        if cx + cw > W or cy + chh > H:
            sub = _crop_to(sub, cx, cy, W, H)
        img.alpha_composite(sub, (cx, cy))
    if focus:
        bbox = find_bbox(root, focus)
        if bbox:
            x, y, w, h = bbox
            pad = int((ui.theme.get("focus") or {}).get("pad", 3))
            width = int((ui.theme.get("focus") or {}).get("width", 3))
            col = _color(ui, "primary")
            layer = Image.new("RGBA", img.size, (0, 0, 0, 0))
            d = ImageDraw.Draw(layer)
            d.rounded_rectangle(
                [x - pad, y - pad, x + w + pad - 1, y + h + pad - 1],
                radius=8, outline=(*col, 255), width=width,
            )
            img.alpha_composite(layer)
        else:
            print(f"WARN focus id {focus!r} 找唔到（唔畫外框）", file=sys.stderr)
    return img, W, H


def main(argv: list[str] | None = None) -> int:
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("--ui-dir", default=str(DEFAULT_UI_DIR))
    ap.add_argument("--page", default="all", help="page id 或 all")
    ap.add_argument("--focus", default=None, help="畫焦點外框嘅 widget id")
    ap.add_argument("--scale", type=int, default=2, help="整數放大倍率（預覽用）")
    ap.add_argument("--out", default=None, help="輸出 PNG 或資料夾")
    ap.add_argument("--flat-scale", action="store_true", help="用最近鄰放大（預設已係）")
    args = ap.parse_args(argv)

    try:
        from PIL import Image  # noqa: F401
    except ImportError:
        print("需要 Pillow：pip install pillow", file=sys.stderr)
        return 2

    ui = UiDesign(Path(args.ui_dir))
    if ui.rep.errors:
        print("設計有 error，先修好再預覽：", file=sys.stderr)
        for e in ui.rep.errors:
            print(f"  ERROR {e}", file=sys.stderr)
        return 1

    pages = list(ui.pages.items())
    if args.page != "all":
        if args.page not in ui.pages:
            print(f"搵唔到 page {args.page!r}（有：{sorted(ui.pages)}）", file=sys.stderr)
            return 2
        pages = [(args.page, ui.pages[args.page])]

    out = Path(args.out) if args.out else DEFAULT_OUT
    if out.suffix.lower() == ".png" and len(pages) == 1:
        out.parent.mkdir(parents=True, exist_ok=True)
        targets = [out]
    else:
        out.mkdir(parents=True, exist_ok=True)
        targets = [out / f"{pid}{'-focus' if args.focus else ''}.png" for pid, _ in pages]

    missing_all: dict[str, set[int]] = {}
    for (pid, page), target in zip(pages, targets):
        img, W, H = render_page(ui, page, args.focus)
        if args.scale != 1:
            img = img.resize((W * args.scale, H * args.scale), Image.NEAREST)
        img.convert("RGB").save(target)
        for role, font in ui.fonts.items():
            if font.missing:
                missing_all.setdefault(role, set()).update(font.missing)
        print(f"✓ {pid} → {target}  ({W}×{H} @ {args.scale}×)")

    for role, cps in missing_all.items():
        print(f"WARN 字型 {role} 缺字：{', '.join(f'U+{c:04X}' for c in sorted(cps))}")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
