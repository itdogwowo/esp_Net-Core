#!/usr/bin/env python3
"""Generate docs/00_pm/boot.svg — 開機流程：系統階段 × State manager 資料層。

2026-12-11 更新：
  · 保留 B01–B11 的實際 boot 次序（boot.c stages[]）。
  · 右側新增「資料層」：State manager 開機掃 FAT metadata、JSON domain parse、
    .nce/.nct 只 index、effect/task manager 拿 path 後自己 load。
  · State manager 的 cache 只存 path/kind/size/mtime；唔存 payload／parsed object／handle。

    python tools/boot_diagram.py [out.svg]
"""
import sys
from pathlib import Path

W, H = 1800, 1480
INK = "#17191C"
INK2 = "#3D4247"
MUTED = "#6E747B"
FAINT = "#9AA0A6"
RULE = "#DCD8CE"
PAPER = "#FBFAF6"
WHITE = "#FFFFFF"

C_PREP = "#8A6A2F"
C_STATE = "#6B4C9A"
C_CAP = "#1F5F8B"
C_HW = "#5A6169"
C_MEM = "#7A4E8C"
C_TASK = "#A8661B"
C_LINK = "#2E6B4F"
C_BAD = "#A04A3A"

SANS = "'Segoe UI','Noto Sans TC','Microsoft JhengHei','PingFang TC',sans-serif"
MONO = "'Cascadia Mono','Consolas','SF Mono',monospace"

out = []


def esc(s):
    return s.replace("&", "&amp;").replace("<", "&lt;").replace(">", "&gt;")


def text(x, y, s, fs=14, fill=INK, weight=400, mono=False, anchor="start"):
    fam = MONO if mono else SANS
    out.append(f'<text x="{x:.1f}" y="{y:.1f}" font-family="{fam}" font-size="{fs}" '
               f'font-weight="{weight}" fill="{fill}" text-anchor="{anchor}">{esc(s)}</text>')


def rect(x, y, w, h, fill=WHITE, stroke=RULE, sw=1, rx=8, op=1.0):
    out.append(f'<rect x="{x:.1f}" y="{y:.1f}" width="{w:.1f}" height="{h:.1f}" '
               f'rx="{rx}" fill="{fill}" stroke="{stroke}" stroke-width="{sw}" opacity="{op}"/>')


def line(x1, y1, x2, y2, color=RULE, sw=1, dash=None):
    d = f' stroke-dasharray="{dash}"' if dash else ""
    out.append(f'<line x1="{x1:.1f}" y1="{y1:.1f}" x2="{x2:.1f}" y2="{y2:.1f}" '
               f'stroke="{color}" stroke-width="{sw}"{d}/>')


def path(d, color=RULE, sw=1.4, dash=None, fill="none", arrow=False):
    d2 = f' stroke-dasharray="{dash}"' if dash else ""
    marker = ' marker-end="url(#arrow)"' if arrow else ""
    out.append(f'<path d="{d}" fill="{fill}" stroke="{color}" stroke-width="{sw}"{d2}{marker}/>')


def box(x, y, w, h, title, lines, color, fill=WHITE, title_fs=17, body_fs=14,
        badge=None, highlight=False):
    rect(x, y, w, h, fill, color if highlight else RULE, 2 if highlight else 1, 8)
    out.append(f'<rect x="{x}" y="{y}" width="6" height="{h}" rx="3" fill="{color}"/>')
    if badge:
        text(x + 22, y + 27, badge, 11.5, color, 600, mono=True)
        const_w = max(52.0, len(badge) * 7.4)
        text(x + 22 + const_w + 16, y + 28, title, title_fs, INK, 600)
    else:
        text(x + 22, y + 28, title, title_fs, INK, 600)
    for i, ln in enumerate(lines):
        text(x + 22, y + 56 + i * 22, ln, body_fs, INK2)


def panel_box(x, y, w, h, title, lines, color):
    rect(x, y, w, h, WHITE, RULE, 1, 8)
    out.append(f'<rect x="{x}" y="{y}" width="{w}" height="30" rx="8" fill="{color}"/>')
    out.append(f'<rect x="{x}" y="{y+22}" width="{w}" height="8" fill="{color}"/>')
    text(x + 16, y + 21, title, 15, WHITE, 600)
    for i, ln in enumerate(lines):
        text(x + 16, y + 54 + i * 21, ln, 13.2, INK2)


# ── 主流程（直向）────────────────────────────────────────────────
MX, MW = 80, 950
ROWS = [
    dict(id="B01", title="banner + NVS", color=C_PREP, h=96,
         lines=["reset hold → NVS init → 最早 log hook；印 chip／cores／PSRAM"],
         note="準備"),
    dict(id="B02", title="storage + boot record + seed", color=C_PREP, h=118,
         lines=["掛 /data；format pending；seed config／pixel／ui 目錄＋registry",
                "讀 boot record；cID／卷標；config 型別化"],
         note="準備"),
    dict(id="B02·S1", title="State manager boot：FAT metadata＋輕量 cache", color=C_STATE, h=142,
         lines=["load NCSTATE／NCSTORE；掃所有 resource metadata",
                "index：path／kind／size／mtime＋gen（唔讀 payload／唔 hash／唔 parse）",
                "local mode watcher（有檔→local，刪光→source none）"],
         note="資料"),
    dict(id="B03–B05", title="capability + hwcheck + hardware", color=C_CAP, h=118,
         lines=["cores／USB 人格；hw claim；router；PWM／ETH",
                "config 已型別化；state override 喺 hardware 之前套用"],
         note="能力"),
    dict(id="B06–B07", title="declare + commit", color=C_MEM, h=118,
         lines=["decoders；tasks plan；route→core",
                "plan carve；net lines 宣告；WiFi gate"],
         note="記憶體"),
    dict(id="B08·S2/S3", title="start＋JSON domains＋container 登記", color=C_TASK, h=154,
         lines=["JSON：config／UI／pixel／mode domain parse＋validate（cache 由 domain 決定）",
                ".nce／.nct：effect／task manager 向 state manager 拿 path，load 時才驗 CRC／ABI",
                "task on_start；pixel 任務；UI init"],
         note="任務"),
    dict(id="B09", title="USB", color=C_LINK, h=96,
         lines=["JTAG／OTG；CDC／MSC；/data 歸屬（APP 或 host）"],
         note="通道"),
    dict(id="B10", title="channels", color=C_LINK, h=118,
         lines=["net lines、USB bus、decode loops",
                "HTTP／WS／TCP／UDP listener；tasks loop 開跑"],
         note="通道"),
    dict(id="B11", title="UI start page + account", color=C_LINK, h=118,
         lines=["/ui/start → ui.json.start → project.start",
                "first frame；heap／PSRAM 帳；app_main 只剩心跳"],
         note="收尾"),
]
TOP = 150
RH = 128
for i, r in enumerate(ROWS):
    r["y"] = TOP + i * RH

BOX_H = 1740

def build():
    out.clear()
    out.append(f'<svg xmlns="http://www.w3.org/2000/svg" width="{W}" height="{H}" '
               f'viewBox="0 0 {W} {H}" font-family="{SANS}">')
    out.append('<defs><marker id="arrow" viewBox="0 0 10 10" refX="9" refY="5" '
               'markerWidth="6" markerHeight="6" orient="auto-start-reverse">'
               f'<path d="M 0 0 L 10 5 L 0 10 z" fill="{MUTED}"/></marker></defs>')
    rect(0, 0, W, H, PAPER, PAPER, 0, 0)

    text(MX, 50, "開機流程：系統階段 × State manager 資料層", 28, INK, 600)
    text(MX, 80, "左：boot.c stages[] 的 B01–B11；右：資料層（S1–S3 唔係獨立 boot stage，"
                 "係 B02／B08 內發生的資料工作）。", 14, MUTED)
    text(W - 40, 80, "2026-12-11 更新", 12, FAINT, anchor="end")

    # 左側 phase 標籤
    for r in ROWS:
        y = r["y"]
        text(24, y + 28, r["note"], 11, FAINT, 500, anchor="start")
        line(24, y + 38, 24, y + r["h"] - 10, RULE, 1)

    # 主流程框＋箭頭
    for i, r in enumerate(ROWS):
        y = r["y"]
        highlight = r["id"] in ("B02·S1", "B08·S2/S3")
        box(MX, y, MW, r["h"], r["title"], r["lines"], r["color"],
            highlight=highlight, badge=r["id"])
        if i < len(ROWS) - 1:
            y2 = y + r["h"]
            path(f"M {MX + MW/2} {y2} L {MX + MW/2} {y2 + 20}",
                 color=MUTED, sw=1.6, arrow=True)

    # 右側資料層 panel
    PX, PW = 1110, 650
    text(PX, 128, "資料層（State manager 統一索引；domain 自己 parse／執行）", 15, INK, 600)
    rect(PX, 140, PW, 900, WHITE, RULE, 1, 10, 0.55)

    panel_box(PX + 18, 158, PW - 36, 246, "S1 · State manager", [
        "開機掃 FAT metadata：path／kind／size／mtime",
        "唔讀 payload、唔 hash、唔 parse、唔存 handle",
        "file index＋gen；hot change 只係 gen++",
        "cache 最輕：冇 JSON／container／offset",
        "local mode watcher：有檔 local 贏；刪光 source none",
        "唔掃 /data/cache；但會讀自己的 index cache",
    ], C_STATE)

    panel_box(PX + 18, 424, PW - 36, 196, "S2 · JSON domains", [
        "config／UI／pixel／mode 各自 parse＋validate",
        "parsed cache 由 domain 決定，不由 state manager hash",
        "source token＝path／size／mtime 或 dir gen（統一套用）",
        "壞一筆跳過；domain fallback embedded／上次有效",
    ], C_CAP)

    panel_box(PX + 18, 640, PW - 36, 210, "S3 · .nce／.nct containers", [
        "state manager 只 index：path／kind／size／mtime",
        "effect／task manager 拿 path，自己 open／validate／load",
        "唔查 cache、唔比新舊、唔 hash；CRC／ABI 在 load 時驗",
        "runtime handle 留在 manager table，不進 state manager",
    ], C_TASK)

    panel_box(PX + 18, 870, PW - 36, 150, "Write-back／cache 邊界", [
        "權威 state：state manager set→commit（NVS／FILE）",
        "resource 檔：file action／task manager 寫→notify state",
        "cache：domain 自己寫，key 用 source token；可重建",
    ], C_LINK)

    # 由主流程指向 panel
    path(f"M {MX + MW} {ROWS[2]['y'] + 50} L {PX} {ROWS[2]['y'] + 50}",
         color=C_STATE, sw=1.5, dash="5 4", arrow=True)
    path(f"M {MX + MW} {ROWS[5]['y'] + 50} L {PX} {ROWS[5]['y'] + 50}",
         color=C_TASK, sw=1.5, dash="5 4", arrow=True)
    text(MX + MW + 12, ROWS[2]['y'] + 40, "index", 11, C_STATE, 600)
    text(MX + MW + 12, ROWS[5]['y'] + 40, "query", 11, C_TASK, 600)

    # 底部三條規則
    by = 1310
    rect(MX, by, W - MX - 40, 110, WHITE, RULE, 1, 8, 0.7)
    text(MX + 20, by + 30, "一句話記住", 13, INK, 600)
    text(MX + 20, by + 58, "State manager 答「有咩檔、係咩 kind、幾時變」；domain 答「係咩、能唔能用」；"
                           "effect／task manager 答「幾時 load／跑」。", 13.5, INK2)
    text(MX + 20, by + 84, "State manager 不讀 payload、不 hash、不 parse、不存 handle；"
                           "cache 只存最輕 metadata。", 13.5, MUTED)

    # 圖例
    ly = H - 24
    lx = MX
    for name, col in [("準備", C_PREP), ("資料", C_STATE), ("能力", C_CAP),
                      ("記憶體", C_MEM), ("任務", C_TASK), ("通道", C_LINK)]:
        out.append(f'<rect x="{lx}" y="{ly-8}" width="5" height="11" rx="2" fill="{col}"/>')
        text(lx + 10, ly, name, 11, MUTED)
        lx += 10 + len(name) * 12 + 18

    out.append("</svg>")
    return H


def main():
    build()
    dst = Path(sys.argv[1]) if len(sys.argv) > 1 else Path("docs/00_pm/boot.svg")
    dst.parent.mkdir(parents=True, exist_ok=True)
    dst.write_text("\n".join(out), encoding="utf-8")
    print(f"{dst}  ({W}×{H})")


if __name__ == "__main__":
    main()
