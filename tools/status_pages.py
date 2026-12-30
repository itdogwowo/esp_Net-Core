#!/usr/bin/env python3
"""status.md 分頁系統（2026-12-22）。

`docs/00_pm/status.md` 原本 1.9 MB／27,660 行／906 節。由 2026-12-22 起：
  · `docs/00_pm/status.md`                = 分頁索引（頁碼表 + 最新節 + 全 § 目錄）
  · `docs/00_pm/status/page-NN.md`        = 內容頁，每頁 100 個 §7.x
  · `docs/00_pm/status/overview.md`       = 原 status.md 頭部「1–9 總覽」
  · 每節前有 `<a id="7-N"></a>`（重號：第二個 7.472 → `7-472-2`）

用法：
  python3 tools/status_pages.py check      # 驗頁範圍／anchor／index 同步
  python3 tools/status_pages.py find 780   # §7.780 喺邊頁／anchor
  python3 tools/status_pages.py index      # 由 page-*.md 重建 status.md 索引
  python3 tools/status_pages.py split      # 一次性：由舊嘅大 status.md 切頁（已切就唔好再跑）

新增一節：
  1. 加去最後一頁（現時 `status/page-11.md`）尾；heading 寫 `### 7.1xxx ...`，前面加
     `<a id="7-1xxx"></a>`（格式照舊節）。
  2. 跑 `python3 tools/status_pages.py index` 重建索引。
  3. 跑 `python3 tools/status_pages.py check`。
  若 § 過 1100 → 開 `page-12.md`（頁界 = 每 100 個 §：7.1101–7.1200）並加齊 nav。
"""
from __future__ import annotations

import argparse
import re
import sys
from pathlib import Path

ROOT = Path(__file__).resolve().parent.parent
DOCS = ROOT / "docs" / "00_pm"
INDEX = DOCS / "status.md"
OUT = DOCS / "status"
PAGE_SIZE = 100

HEAD_RE = re.compile(r"^### 7\.(\d+)(?![.\d])[^\n]*$", re.M)
ANCHOR_HEAD_RE = re.compile(r'<a id="(7-\d+(?:-\d+)?)"></a>\n\n(### 7\.(\d+)(?![.\d])[^\n]*)')
DATE_RE = re.compile(r"(\d{4}-\d{2}-\d{2})")


def page_no_for_section(n: int) -> int:
    return (n - 1) // PAGE_SIZE + 1


def expected_range(pno: int) -> tuple[int, int]:
    return (pno - 1) * PAGE_SIZE + 1, pno * PAGE_SIZE


def page_path(pno: int) -> Path:
    return OUT / f"page-{pno:02d}.md"


def _date_of(title: str) -> str:
    m = DATE_RE.search(title)
    return m.group(1) if m else "—"


def _size_kb(path: Path) -> int:
    """檔案大小（KB），以正規化後的內容計。

    `st_size` 會跟 checkout 的換行（LF／CRLF）變，令同一個 commit 在 macOS
    同 Windows 得出唔同索引；所以用 read_text() 正規化換行後再計 UTF-8 bytes。
    """
    return len(path.read_text(encoding="utf-8").encode("utf-8")) // 1024


def _anchor_seq(sections):
    """sections: [(n, heading)] → [anchor]（重號第二個以上加 -2/-3）。"""
    occ: dict[int, int] = {}
    out = []
    for n, _ in sections:
        occ[n] = occ.get(n, 0) + 1
        out.append(f"7-{n}" if occ[n] == 1 else f"7-{n}-{occ[n]}")
    return out


def _parse_sections_from_old(text: str):
    """由舊大 status.md 切出 [(n, heading, body)]；body 由 heading 行到下一 heading 前。"""
    matches = list(HEAD_RE.finditer(text))
    if not matches:
        raise SystemExit("status.md 搵唔到 ### 7.x heading")
    secs = []
    for i, m in enumerate(matches):
        n = int(m.group(1))
        end = matches[i + 1].start() if i + 1 < len(matches) else len(text)
        body = text[m.start():end]
        heading = body.splitlines()[0]
        secs.append((n, heading, body))
    return secs


def parse_pages():
    """回 [(pno, path, [(n, anchor, heading)])]；亦驗 basic 結構。"""
    pages = []
    files = sorted(OUT.glob("page-*.md"))
    for p in files:
        m = re.fullmatch(r"page-(\d+)\.md", p.name)
        if not m:
            continue
        pno = int(m.group(1))
        text = p.read_text(encoding="utf-8")
        got = [(int(mm.group(3)), mm.group(1), mm.group(2))
               for mm in ANCHOR_HEAD_RE.finditer(text)]
        if not got:
            raise SystemExit(f"{p.name}: 搵唔到 <a id=...>＋### 7.x heading")
        pages.append((pno, p, got))
    return pages


def build_index_text(pages) -> str:
    all_secs = []
    for pno, p, got in pages:
        for n, anchor, heading in got:
            all_secs.append((pno, p.name, n, anchor, heading))

    L = []
    L.append("# 專案現況總結（分頁索引）")
    L.append("")
    L.append("> **用途**：所有「已驗證的事實、已定案的設計、還沒做的事」；細節連到對應文件。")
    L.append("> **2026-12-22 起分頁**：原本 1.9 MB／27,660 行／900 幾節嘅 `status.md`，由今次起")
    L.append("> 分頁（**每頁 100 個 §7.x**）。本檔＝入口／索引；全部內容原封不動喺")
    L.append("> [`status/page-NN.md`](status/page-01.md)，**§ 編號唔變**。")
    L.append(">")
    L.append("> - 睇最新 → 下面「最新一節」，或去最後一頁。")
    L.append("> - 搵 `§7.xxx` → 下面「頁碼表」／「全 § 目錄」，或 `python3 tools/status_pages.py find 780`。")
    L.append("> - 舊頂部「1. 這是什麼 … 9. 文件索引」→ [`status/overview.md`](status/overview.md)（原封保留）。")
    L.append("> - 新一節：加去最後一頁尾（heading `### 7.N ...` ＋ `<a id=\"7-N\"></a>`）→")
    L.append(">   `python3 tools/status_pages.py index` → `check`。現時最後一頁 page-11（§7.1001–§7.1100），過 §7.1100 開 page-12。")
    L.append("")
    L.append("## 最新一節")
    L.append("")
    for pno, fname, n, anchor, heading in all_secs[-8:]:
        L.append(f"- [{heading[4:]}](status/{fname}#{anchor})")
    L.append("")
    L.append("## 頁碼表")
    L.append("")
    L.append("| 頁 | § 範圍 | 日期 | 節數 | 大細 |")
    L.append("|---|---|---|---:|---:|")
    for pno, p, got in pages:
        ns = [g[0] for g in got]
        dates = [d for d in (_date_of(g[2]) for g in got) if d != "—"]
        span = f"§7.{min(ns)}–§7.{max(ns)}"
        dates_s = f"{dates[0]} – {dates[-1]}" if dates else "—"
        size_kb = _size_kb(p)
        L.append(f"| [{p.name}](status/{p.name}) | {span} | {dates_s} | {len(ns)} | {size_kb} KB |")
    L.append("")
    L.append("## 全 § 目錄")
    L.append("")
    for pno, p, got in pages:
        ns = [g[0] for g in got]
        L.append(f"**{p.name} · §7.{min(ns)}–§7.{max(ns)}**")
        L.append("")
        for n, anchor, heading in got:
            L.append(f"- [{heading[4:]}](status/{p.name}#{anchor})")
        L.append("")
    L.append("---")
    L.append("")
    L.append("> 呢個索引由 `python3 tools/status_pages.py index` 產生（唔好手改）；")
    L.append("> `python3 tools/status_pages.py check` 會驗證。")
    L.append("")
    return "\n".join(L)


def write_index():
    pages = parse_pages()
    if not pages:
        print("冇 page-*.md（未 split？）", file=sys.stderr)
        return 1
    text = build_index_text(pages)
    old = INDEX.read_text(encoding="utf-8") if INDEX.exists() else None
    if old == text:
        print("status.md 索引已最新")
    else:
        INDEX.write_text(text, encoding="utf-8")
        print(f"status.md 索引已寫入（{len(text.encode('utf-8'))} B）")
    return 0


def do_split():
    if OUT.exists() and any(OUT.glob("page-*.md")):
        print("status/ 已有 page-*.md；split 只可以跑一次", file=sys.stderr)
        return 1
    text = INDEX.read_text(encoding="utf-8")
    matches = list(HEAD_RE.finditer(text))
    if not matches:
        print("搵唔到 ### 7.x heading", file=sys.stderr)
        return 1
    top = text[:matches[0].start()].rstrip() + "\n"
    secs = _parse_sections_from_old(text)
    # heading 必須按 § 號非遞減
    nums = [s[0] for s in secs]
    if any(b < a for a, b in zip(nums, nums[1:])):
        print("heading 號唔係順序 → 唔識切", file=sys.stderr)
        return 1
    OUT.mkdir(parents=True, exist_ok=True)

    # overview.md：原頂部（去掉原 # title），加 header/nav
    top_body = top
    if top_body.startswith("# "):
        top_body = top_body.split("\n", 1)[1].lstrip("\n")
    ov = [
        "# status · overview（原 status.md 頭部「1–9 總覽」）",
        "",
        "> 2026-12-22：原封由 `docs/00_pm/status.md` 頭部搬出（原本 1–9 節）。",
        "> 最新狀態睇 [分頁索引](../status.md) 嘅「最新一節」／最後一頁。",
        "",
        "---",
        "",
        top_body.rstrip(),
        "",
    ]
    (OUT / "overview.md").write_text("\n".join(ov), encoding="utf-8")

    groups: dict[int, list] = {}
    for sec in secs:
        groups.setdefault(page_no_for_section(sec[0]), []).append(sec)
    pnos = sorted(groups)
    anchors_by_idx = _anchor_seq([(s[0], s[1]) for s in secs])

    # build pages
    page_files = []
    idx = 0
    for pno in pnos:
        g = groups[pno]
        n0, n1 = g[0][0], g[-1][0]
        dates = [d for d in (_date_of(s[1]) for s in g) if d != "—"]
        ds = f"{dates[0]} – {dates[-1]}" if dates else "—"
        prev_link = f"[← 上一頁](page-{pno - 1:02d}.md)" if pno - 1 in groups else "← 第一頁"
        next_link = f"[下一頁 →](page-{pno + 1:02d}.md)" if pno + 1 in groups else "最後一頁 →"
        head = [
            f"# status · 第 {pno:02d} 頁 / 共 {len(pnos):02d} 頁（§7.{n0}–§7.{n1}）",
            "",
            f"> **分頁**：{prev_link} · [索引](../status.md) · {next_link}",
            f"> **日期**：{ds}　｜　**節數**：{len(g)}　｜　每頁 100 個 §；原封由 `status.md` 切出。",
            "",
            "---",
            "",
        ]
        body = []
        for (n, heading, text_) in g:
            a = anchors_by_idx[idx]; idx += 1
            sec_text = text_.rstrip("\n") + "\n"
            body.append(f'<a id="{a}"></a>\n\n{sec_text}')
        tail = ["", "---", "", f"{prev_link} · [索引](../status.md) · {next_link}", ""]
        p = page_path(pno)
        p.write_text("\n".join(head) + "\n".join(body) + "\n".join(tail), encoding="utf-8")
        page_files.append(p)
        print(f"wrote {p.name}  §7.{n0}–§7.{n1}  {len(g)} 節  {_size_kb(p)} KB")

    rc = write_index()
    print(f"overview.md { _size_kb(OUT / 'overview.md') } KB；索引 {_size_kb(INDEX)} KB")
    return rc


def do_check():
    errs = []
    pages = parse_pages()
    if not pages:
        errs.append("冇 page-*.md")
    pnos = [p[0] for p in pages]
    if pnos != list(range(1, len(pages) + 1)):
        errs.append(f"頁號唔連續：{pnos}")
    occ: dict[int, int] = {}
    for pno, p, got in pages:
        lo, hi = expected_range(pno)
        ns = [g[0] for g in got]
        bad = [n for n in ns if not (lo <= n <= hi)]
        if bad:
            errs.append(f"{p.name}: § {bad[:5]} 唔喺 §7.{lo}–§7.{hi}")
        if ns != sorted(ns):
            errs.append(f"{p.name}: § 唔順序")
        for n, anchor, heading in got:
            occ[n] = occ.get(n, 0) + 1
            want = f"7-{n}" if occ[n] == 1 else f"7-{n}-{occ[n]}"
            if anchor != want:
                errs.append(f"{p.name}: anchor {anchor} 應為 {want}（{heading[:40]}）")
        txt = p.read_text(encoding="utf-8")
        if "[索引](../status.md)" not in txt:
            errs.append(f"{p.name}: 冇索引 nav")
    if not (OUT / "overview.md").is_file():
        errs.append("缺 overview.md")
    # index sync
    want = build_index_text(pages) if pages else ""
    have = INDEX.read_text(encoding="utf-8") if INDEX.exists() else ""
    if have != want:
        errs.append("status.md 索引同 page-*.md 唔同步 → 跑 `python3 tools/status_pages.py index`")
    # headings 不能有漏 anchor 嘅 ### 7.x
    for pno, p, got in pages:
        txt = p.read_text(encoding="utf-8")
        all_heads = len(HEAD_RE.findall(txt))
        if all_heads != len(got):
            errs.append(f"{p.name}: ### 7.x heading {all_heads} 個但 anchor {len(got)} 個（漏 anchor）")
    if errs:
        print("status_pages check: FAIL")
        for e in errs[:20]:
            print("  -", e)
        return 1
    total = sum(len(g) for _, _, g in pages)
    print(f"status_pages check: OK — {len(pages)} 頁、{total} 節、索引 {INDEX.stat().st_size // 1024} KB")
    return 0


def do_find(num: str):
    want = num.strip().lstrip("§").removeprefix("7.")
    try:
        n = int(want)
    except ValueError:
        print("用法：find <7.xxx 或 xxx>", file=sys.stderr)
        return 2
    pages = parse_pages()
    hits = [(pno, p, a, h) for pno, p, got in pages for (nn, a, h) in got if nn == n]
    if not hits:
        print(f"搵唔到 §7.{n}", file=sys.stderr)
        return 1
    for pno, p, a, h in hits:
        print(f"§7.{n} → {p.relative_to(ROOT)}  (#{a})")
        print(f"        {h}")
    return 0


def main(argv=None):
    ap = argparse.ArgumentParser(description="status.md 分頁工具")
    sub = ap.add_subparsers(dest="cmd")
    sub.add_parser("check")
    sub.add_parser("index")
    sub.add_parser("split")
    f = sub.add_parser("find"); f.add_argument("num")
    args = ap.parse_args(argv)
    if args.cmd == "split":
        return do_split()
    if args.cmd == "index":
        return write_index()
    if args.cmd == "find":
        return do_find(args.num)
    if args.cmd == "check":
        return do_check()
    ap.print_help()
    return 2


if __name__ == "__main__":
    sys.exit(main())
