#!/usr/bin/env python3
"""UI 設計規格（`firmware/components/ui/lvgl/`＝正式運行版本；工具工作區另用 `--ui-dir web_tools/ui_design`）驗證器 ＋ 基線工具。

設計↔代碼分離嘅閘門：
  · 設計檔（project／theme／pages／fonts／icons／actions／bindings）只係資料；
  · C 側 runtime 之後解釋同一份資料（FAT 熱載入）；
  · 呢支工具喺**編譯之前**就擋住：幾何爆界、未知 token／font／icon／action／binding、
    缺字、設計漂移。

用法：
    python3 tools/ui_spec.py check              # 全套驗證（預設 firmware/components/ui/lvgl/）
    python3 tools/ui_spec.py baseline           # 寫 firmware/components/ui/lvgl/baseline.json
    python3 tools/ui_spec.py check-baseline     # CI：設計檔有冇漂移
    python3 tools/ui_spec.py fonts              # 字型覆蓋率／缺字
    python3 tools/ui_spec.py --json check       # 機器輸出（CI）

退出碼：0 = 全部通過（warning 唔算失敗）；1 = 有 error；2 = 工具／檔案問題。
"""
from __future__ import annotations

import argparse
import hashlib
import json
import re
import sys
from pathlib import Path

TOOLS = Path(__file__).resolve().parent
ROOT = TOOLS.parent
sys.path.insert(0, str(TOOLS))

from ui_fontbin import BinFont  # noqa: E402

DEFAULT_UI_DIR = ROOT / "firmware" / "components" / "ui" / "lvgl"

WIDGET_TYPES = {"screen", "obj", "label", "icon", "switch", "slider", "bar", "arc", "button", "list", "chart"}
NAV_KINDS = {"info", "switch", "enum", "slider", "button", "list", "row"}
BIND_RE = re.compile(r"^[a-z0-9_]+(\.[a-z0-9_]+)+$")
STATE_RE = re.compile(r"^state:([A-Za-z0-9_]+(\.[A-Za-z0-9_]+)+)$")
HEX_COLOR_RE = re.compile(r"^0x[0-9A-Fa-f]{6}$")
_MONT_CHARS: dict[int, set[int] | None] = {}

# runtime C 字串（唔係 pages JSON）：會直接寫入 LVGL label 嘅字（例如
# 「停止／待機／計時中」、mode 名 fallback、「（未有任何模式）」、list 描述）。
# 呢啲字唔喺 pages JSON，舊 validator 掃唔到 → 補字漏咗都照 PASS。
RUNTIME_UI_SOURCES = (
    "firmware/components/tasks/lvgl_task/nc_ui_spec.c",
    "firmware/components/tasks/lvgl_task/nc_ui_data.c",
    "firmware/components/tasks/lvgl_task/nc_lvgl_task.c",
    "firmware/components/tasks/lvgl_task/nc_ui_registry.c",
)


def _strip_c_comments_keep_strings(src: str) -> str:
    """去 C 註解，但保留 string／char literal（唔可以連 string 入面嘅 // 都當註解）。"""
    out: list[str] = []
    i, n, state, quote = 0, len(src), "code", ""
    while i < n:
        c = src[i]
        if state == "code":
            if c in "\"'":
                state, quote = "str", c
                out.append(c)
                i += 1
                continue
            if c == "/" and i + 1 < n and src[i + 1] == "/":
                state = "line"
                i += 2
                continue
            if c == "/" and i + 1 < n and src[i + 1] == "*":
                state = "block"
                i += 2
                continue
            out.append(c)
            i += 1
        elif state == "str":
            out.append(c)
            if c == "\\" and i + 1 < n:
                out.append(src[i + 1])
                i += 2
                continue
            if c == quote:
                state = "code"
            i += 1
        elif state == "line":
            if c == "\n":
                out.append("\n")
                state = "code"
            i += 1
        else:  # block
            if c == "*" and i + 1 < n and src[i + 1] == "/":
                state = "code"
                i += 2
                continue
            if c == "\n":
                out.append("\n")
            i += 1
    return "".join(out)


def _c_call_ranges(src: str, callee: str) -> list[tuple[int, int]]:
    """搵 `callee(...)` 嘅 [start,end) 範圍（處理巢狀括號／string）；用嚟排除 ESP_LOG*。"""
    ranges: list[tuple[int, int]] = []
    pat = re.compile(r"\b" + re.escape(callee) + r"\s*\(")
    pos = 0
    while True:
        m = pat.search(src, pos)
        if not m:
            break
        j = m.end() - 1
        depth = 0
        state, quote = "code", ""
        while j < len(src):
            ch = src[j]
            if state == "code":
                if ch in "\"'":
                    state, quote = "str", ch
                elif ch == "(":
                    depth += 1
                elif ch == ")":
                    depth -= 1
                    if depth == 0:
                        j += 1
                        break
            elif state == "str":
                if ch == "\\":
                    j += 2
                    continue
                if ch == quote:
                    state = "code"
            j += 1
        ranges.append((m.start(), j))
        pos = j
    return ranges


def scan_runtime_ui_strings() -> list[tuple[str, int, str]]:
    """掃 lvgl_task C 檔嘅非 log、非 ASCII string literal（UI 動態文字來源）。"""
    literals: list[tuple[str, int, str]] = []
    seen: set[tuple[str, str]] = set()
    lit_re = re.compile(r'"((?:[^"\\]|\\.)*)"')
    for rel in RUNTIME_UI_SOURCES:
        path = ROOT / rel
        if not path.exists():
            continue
        src = _strip_c_comments_keep_strings(path.read_text(encoding="utf-8", errors="replace"))
        skip = []
        for log_fn in ("ESP_LOGE", "ESP_LOGW", "ESP_LOGI", "ESP_LOGD", "ESP_LOGV"):
            skip += _c_call_ranges(src, log_fn)
        for m in lit_re.finditer(src):
            pos = m.start()
            if any(a <= pos < b for a, b in skip):
                continue
            text = m.group(1)
            if not any(ord(c) > 0x7F for c in text):
                continue
            if (path.name, text) in seen:
                continue
            seen.add((path.name, text))
            line = src.count("\n", 0, pos) + 1
            literals.append((path.name, line, text))
    return literals


def montserrat_chars(size: int) -> set[int] | None:
    """LVGL 內建 Montserrat N 嘅 glyph 覆蓋（theme 數字角色用，唔係 .bin）。"""
    if size in _MONT_CHARS:
        return _MONT_CHARS[size]
    path = (ROOT / "firmware" / "managed_components" / "lvgl__lvgl" / "src" /
            "font" / f"lv_font_montserrat_{size}.c")
    chars = None
    if path.exists():
        chars = {int(x, 16) for x in re.findall(r"/\* U\+([0-9A-Fa-f]+)", path.read_text(encoding="utf-8"))}
    _MONT_CHARS[size] = chars
    return chars


class Report:
    def __init__(self):
        self.errors: list[str] = []
        self.warnings: list[str] = []
        self.notes: list[str] = []

    def err(self, where: str, msg: str) -> None:
        self.errors.append(f"{where}: {msg}")

    def warn(self, where: str, msg: str) -> None:
        self.warnings.append(f"{where}: {msg}")

    def note(self, msg: str) -> None:
        self.notes.append(msg)


def load_json(path: Path, rep: Report, where: str | None = None) -> dict | None:
    where = where or str(path.relative_to(ROOT) if path.is_relative_to(ROOT) else path)
    if not path.exists():
        rep.err(where, "檔案不存在")
        return None
    try:
        data = json.loads(path.read_text(encoding="utf-8"))
    except json.JSONDecodeError as e:
        rep.err(where, f"不是合法 JSON：{e}")
        return None
    if not isinstance(data, dict):
        rep.err(where, "頂層不是物件")
        return None
    return data


def is_int(v) -> bool:
    return isinstance(v, int) and not isinstance(v, bool)


def parse_color(theme: dict, v) -> tuple[int, int, int] | None:
    """token 名或 0xRRGGBB → (r,g,b)。"""
    if not isinstance(v, str):
        return None
    if v in theme.get("colors", {}):
        v = theme["colors"][v]
    if not HEX_COLOR_RE.match(v):
        return None
    n = int(v, 16)
    return (n >> 16) & 0xFF, (n >> 8) & 0xFF, n & 0xFF


def parse_radius(theme: dict, v) -> int | None:
    if is_int(v):
        return v
    if isinstance(v, str) and v in theme.get("radii", {}):
        return theme["radii"][v]
    return None


def sha256(path: Path) -> str:
    """檔案內容的 sha256（text 一律當 LF 計）。

    Windows 的 git 通常 core.autocrlf=true：checkout 出來的 JSON 係 CRLF，而
    baseline.json 係 mac／Linux 用 LF 算出來的。如果照 raw bytes 計 hash，同一份
    內容在 Windows 會「18 個檔案全部漂移」，令 check-baseline 永遠紅
    （2026-12-07 Windows 實測）。所以要 hash 的係內容，唔係換行方式：
    text 模式讀入（universal newlines）再編碼，CRLF 同 LF 得出同一個 hash。
    binfont（.bin）係二進位，照 raw bytes 計。
    """
    h = hashlib.sha256()
    if path.suffix == ".json":
        h.update(path.read_text(encoding="utf-8").encode("utf-8"))
        return h.hexdigest()
    with path.open("rb") as f:
        for chunk in iter(lambda: f.read(1 << 16), b""):
            h.update(chunk)
    return h.hexdigest()


class UiDesign:
    """載入＋驗證 UI 設計目錄（預設 firmware/components/ui/lvgl/）；preview 都共用呢個 class。"""

    def __init__(self, ui_dir: Path = DEFAULT_UI_DIR):
        self.ui_dir = Path(ui_dir)
        self.rep = Report()
        self.project: dict = {}
        self.theme: dict = {}
        self.icons: dict[str, int] = {}
        self.actions: dict[str, dict] = {}
        self.bindings: dict[str, dict] = {}
        self.fonts: dict[str, BinFont] = {}
        self.pages: dict[str, dict] = {}
        self._pending_page_args: list[tuple[str, str, str]] = []
        self._init_state_vars()
        self._load()

    # ── 載入 ──

    def _rel(self, p: Path) -> str:
        try:
            return str(p.relative_to(ROOT))
        except ValueError:
            return str(p)

    def _load(self) -> None:
        rep = self.rep
        project = load_json(self.ui_dir / "project.json", rep)
        if project is None:
            return
        self.project = project
        self.ui_cfg = load_json(self.ui_dir / "ui.json", rep) or {}
        self.categories = {}
        for c in (self.ui_cfg.get("categories") or []):
            cid = c.get("id") if isinstance(c, dict) else None
            if not cid:
                rep.err("ui.json:categories", "每個 category 要有 id")
                continue
            if cid in self.categories:
                rep.err("ui.json:categories", f"category id 重複：{cid}")
                continue
            self.categories[cid] = c

        theme = load_json(self.ui_dir / "theme.json", rep)
        if theme is None:
            return
        self.theme = theme
        self._check_theme()

        icons_doc = load_json(self.ui_dir / "icons.json", rep)
        if icons_doc:
            for name, cp in (icons_doc.get("icons") or {}).items():
                if isinstance(cp, str) and cp.startswith("0x"):
                    self.icons[name] = int(cp, 16)
                else:
                    rep.err(f"icons.json:{name}", "codepoint 要係 '0x....' 字串")

        actions_doc = load_json(self.ui_dir / "actions.json", rep)
        if actions_doc:
            self.actions = actions_doc.get("actions") or {}
            for name, spec in self.actions.items():
                if not isinstance(spec, dict) or not isinstance(spec.get("args", []), list):
                    rep.err(f"actions.json:{name}", "格式應為 {args:[...], desc:...}")

        bindings_doc = load_json(self.ui_dir / "bindings.json", rep)
        if bindings_doc:
            self.bindings = bindings_doc.get("keys") or {}

        # 字型：只載入 project 宣告嘅角色
        for role, spec in (project.get("fonts") or {}).items():
            if not isinstance(spec, dict) or "file" not in spec:
                rep.err("project.json:fonts", f"{role} 缺少 file")
                continue
            path = self.ui_dir / spec["file"]
            if not path.exists():
                rep.err(f"fonts:{role}", f"{spec['file']} 不存在")
                continue
            try:
                self.fonts[role] = BinFont(path, name=f"{role}:{path.name}")
            except ValueError as e:
                rep.err(f"fonts:{role}", str(e))
        for role, f in self.fonts.items():
            if f.compression_id != 0:
                rep.err(f"fonts:{role}", "壓縮字型不支援（要 --no-compress）")
            if f.bpp not in (1, 2, 4, 8):
                rep.err(f"fonts:{role}", f"bpp={f.bpp} 不合理")
            if f.shadowed:
                sample = "".join(chr(c) for c in sorted(f.shadowed)[:8])
                rep.err(
                    f"fonts:{role}",
                    f"cmap 遮蔽：{len(f.shadowed)} 個碼點 LVGL lookup 會返 0（例：{sample}）"
                    "；要重建 cmap（見 tools/ui_font_extend.py 的 SPARSE_FULL 合併）",
                )
            rep.note(
                f"font {role}: {f.name} {f.size}px lineH={f.line_height} "
                f"ascent={f.ascent} descent={f.descent} bpp={f.bpp} "
                f"cmap={len(f._code_to_gid)} usable={len(f._lvgL_gid)} shadowed={len(f.shadowed)}"
            )

        # 頁面：pages/*.json 自動發現（project.pages[] 已廢除）
        for path in sorted((self.ui_dir / "pages").glob("*.json")):
            page = load_json(path, rep)
            if page is None:
                continue
            pid = (page.get("meta") or {}).get("id")
            if not pid:
                rep.err(self._rel(path), "meta.id 缺失")
                continue
            if pid in self.pages:
                rep.err(self._rel(path), f"page id 重複：{pid}")
                continue
            meta = page.get("meta") or {}
            cat = meta.get("category") or "system"
            if cat != "main" and cat not in self.categories:
                rep.err(self._rel(path), f"meta.category={cat!r} 不在 ui.json categories")
            page["_path"] = self._rel(path)
            self.pages[pid] = page
            self._check_page(page)

        # start page 要存在（ui.json.start → project.start fallback）
        start = self.ui_cfg.get("start") or project.get("start")
        if isinstance(start, str) and start:
            sid = Path(start).stem
            if sid not in self.pages:
                rep.err("ui.json:start", f"start page {sid!r} 不在 pages/*.json")

        # page.enter 的 arg 要係已存在 page（延後到全部 page 載入完）
        for path, ak, arg in self._pending_page_args:
            if arg not in self.pages:
                rep.err(path, f"{ak} page.enter arg={arg!r} 不在 pages")

        self.check_osd()
        self._check_runtime_text()

    def _check_runtime_text(self) -> None:
        """C runtime 嘅非 log 中文字串都要喺 zh／zh_s 兩顆字型覆蓋到。

        為什麼要兩顆都查：同一個動態字串可能畀 zh（16px 標題／模式名）或者 zh_s
        （12px 細字）用；舊版只查 pages 靜態 label，漏咗「停止／待機／計時中」、
        mode 目錄名等 C 動態字 → 真機方框但 `ui_spec check` 照 PASS。
        """
        f_zh = self.fonts.get("zh")
        f_zh_s = self.fonts.get("zh_s")
        if f_zh is None or f_zh_s is None:
            return
        lits = scan_runtime_ui_strings()
        missing: dict[str, dict[str, set[str]]] = {}
        for fname, line, text in lits:
            for ch in text:
                if ord(ch) < 0x80:
                    continue
                for role, f in (("zh", f_zh), ("zh_s", f_zh_s)):
                    if not f.has_char(ch):
                        missing.setdefault(role, {}).setdefault(ch, set()).add(f"{fname}:{line}")
        for role in sorted(missing):
            chars = "".join(sorted(missing[role]))
            sites = sorted({s for v in missing[role].values() for s in v})
            self.rep.err(
                f"runtime:{role}",
                f"runtime UI 字串缺字（{len(missing[role])} 字）：{chars}"
                f"（{', '.join(sites[:4])}{'…' if len(sites) > 4 else ''}）",
            )
        if lits:
            self.rep.note(f"runtime UI 字串：{len(lits)} 條（zh＋zh_s 覆蓋檢查）")

    # ── theme ──

    def _check_theme(self) -> None:
        rep, t = self.rep, self.theme
        if not isinstance(t.get("colors"), dict) or not t["colors"]:
            rep.err("theme.json", "colors 缺失／為空")
        else:
            for k, v in t["colors"].items():
                if not (isinstance(v, str) and HEX_COLOR_RE.match(v)):
                    rep.err(f"theme.json:colors.{k}", f"{v!r} 不是 0xRRGGBB")
        if not isinstance(t.get("radii"), dict):
            rep.err("theme.json", "radii 缺失")
        for k, v in (t.get("radii") or {}).items():
            if not is_int(v) or v < 0:
                rep.err(f"theme.json:radii.{k}", f"{v!r} 不是非負整數")
        if not isinstance(t.get("fonts"), dict):
            rep.err("theme.json", "fonts 缺失")
        for k, v in (t.get("fonts") or {}).items():
            if not is_int(v) or v <= 0:
                rep.err(f"theme.json:fonts.{k}", f"{v!r} 不是正整數")
        focus = t.get("focus") or {}
        for k in ("width", "pad"):
            if not is_int(focus.get(k)) or focus[k] < 0:
                rep.err(f"theme.json:focus.{k}", f"{focus.get(k)!r} 不是非負整數")

        proj_theme = (self.project.get("theme") or {})
        if proj_theme.get("id") != t.get("id"):
            rep.err("project.json:theme", f"id={proj_theme.get('id')!r} 同 theme.json {t.get('id')!r} 不符")
        if proj_theme.get("version") != t.get("version"):
            rep.err(
                "project.json:theme",
                f"version={proj_theme.get('version')!r} 同 theme.json {t.get('version')!r} 不符",
            )

    # ── state manager 變量（NCSTATE class=value）──

    def _init_state_vars(self) -> None:
        self.state_vars: set[str] = set()
        self.state_var_ids: set[int] = set()
        p = ROOT / "schema" / "state-keys.json"
        try:
            doc = json.loads(p.read_text(encoding="utf-8"))
        except (OSError, json.JSONDecodeError):
            return
        for k in doc.get("keys", []):
            if k.get("class") != "value":
                continue
            if isinstance(k.get("name"), str):
                self.state_vars.add(k["name"])
            unit = k.get("unit")
            leaf = str(k.get("path", "")).split(":", 1)[-1].split(".")[-1].split("[")[0]
            if unit and leaf:
                self.state_vars.add(f"{unit}.{leaf}")
            try:
                self.state_var_ids.add(int(str(k.get("id")), 16))
            except ValueError:
                pass

    def _state_var_ok(self, name: str) -> bool:
        if name in self.state_vars:
            return True
        try:
            return int(name, 0) in self.state_var_ids
        except ValueError:
            try:
                return int(name, 16) in self.state_var_ids
            except ValueError:
                return False

    # ── page ──

    def _check_cmd_spec(self, spec, path: str, key: str) -> None:
        steps = spec if isinstance(spec, list) else [spec]
        if not steps or len(steps) > 4:
            self.rep.err(path, f"{key} command 要 1–4 step")
            return
        for st in steps:
            if not isinstance(st, dict):
                self.rep.err(path, f"{key} command step 要 object")
                return
            cmd = st.get("cmd")
            ok = isinstance(cmd, int) or (
                isinstance(cmd, str) and (cmd.lower().startswith("0x") or cmd.isdigit()))
            if not ok:
                self.rep.err(path, f"{key}.cmd={cmd!r} 要整數／0x 字串")
            data = st.get("data", [])
            if not isinstance(data, list) or len(data) > 8:
                self.rep.err(path, f"{key}.data 要 array（≤8）")
                continue
            for d in data:
                if isinstance(d, (int, float)):
                    continue
                if isinstance(d, str):
                    if d.startswith("state:"):
                        if d[6:] not in self.bindings:
                            self.rep.err(path, f"{key}.data state:{d[6:]} 唔在 bindings.json")
                        continue
                    if d.startswith("var:"):
                        if not self._state_var_ok(d[4:]):
                            self.rep.err(path, f"{key}.data var:{d[4:]} 唔在 state-keys.json class=value")
                        continue
                    if d in ("self.value", "item.id"):
                        continue
                    if d.startswith("0x") or d.isdigit():
                        continue
                if isinstance(d, dict) and isinstance(d.get("from"), str):
                    src = d["from"]
                    if src.startswith("state:"):
                        if src[6:] not in self.bindings:
                            self.rep.err(path, f"{key}.data from state:{src[6:]} 唔在 bindings.json")
                        continue
                    if src.startswith("var:"):
                        if not self._state_var_ok(src[4:]):
                            self.rep.err(path, f"{key}.data from var:{src[4:]} 唔在 state-keys.json class=value")
                        continue
                    if src in ("self.value", "item.id") or src.startswith("0x") or src.isdigit():
                        continue
                self.rep.err(path, f"{key}.data item={d!r} 唔識解析")

    def _check_page(self, page: dict) -> None:
        rep = self.rep
        where = page.get("_path", "page")
        meta = page.get("meta") or {}
        for k in ("id", "title", "order"):
            if k not in meta:
                rep.err(where, f"meta.{k} 缺失")
        if not is_int(meta.get("order")):
            rep.err(where, "meta.order 要係整數")
        if "icon" in meta and meta["icon"] not in self.icons:
            rep.err(where, f"meta.icon={meta['icon']!r} 不在 icons.json")
        if "accent" in meta and parse_color(self.theme, meta["accent"]) is None:
            rep.err(where, f"meta.accent={meta['accent']!r} 不是 theme token／0xRRGGBB")

        root = page.get("root")
        if not isinstance(root, dict) or root.get("type") != "screen":
            rep.err(where, "root 要係 type=screen")
            return
        W = (self.project.get("display") or {}).get("w")
        H = (self.project.get("display") or {}).get("h")
        for k in ("w", "h"):
            if not is_int((self.project.get("display") or {}).get(k)):
                rep.err("project.json:display", f"{k} 要係整數")

        node_ids: set[str] = set()
        texts: list[tuple[str, str]] = []  # (text, role)

        def walk(node, pw: int, ph: int, path: str, depth: int,
                 allow_overflow: bool = False) -> None:
            if not isinstance(node, dict):
                rep.err(path, "node 不是物件")
                return
            ntype = node.get("type")
            if ntype not in WIDGET_TYPES:
                rep.err(path, f"未知 type={ntype!r}（可用：{sorted(WIDGET_TYPES)}）")
                return
            if ntype == "screen":
                rep.err(path, "screen 只可以係 root")
                return

            nid = node.get("id")
            if nid is not None:
                if not isinstance(nid, str) or not re.match(r"^[a-z0-9_]+$", nid):
                    rep.err(path, f"id={nid!r} 只准小寫英數底線")
                elif nid in node_ids:
                    rep.err(path, f"id 重複：{nid}")
                else:
                    node_ids.add(nid)

            # 幾何
            for k in ("x", "y", "w", "h"):
                if k in node and not is_int(node[k]):
                    rep.err(path, f"{k}={node[k]!r} 要係整數")
            x = node.get("x", 0)
            y = node.get("y", 0)

            # 文字／字型
            role = node.get("font", "zh")
            if ntype == "label":
                txt = node.get("text")
                bind = node.get("bind")
                if txt is None and not bind:
                    rep.err(path, "label 要有 text 或 bind")
                if txt is not None:
                    if not isinstance(txt, str):
                        rep.err(path, "text 要係字串")
                    else:
                        texts.append((txt, role))
                if role not in self.fonts and role not in (self.theme.get("fonts") or {}):
                    rep.err(path, f"font={role!r} 未知（可用：bin 字型 {sorted(self.fonts)} "
                                  f"＋ theme 字級 {sorted((self.theme.get('fonts') or {}))}）")
            if ntype == "icon":
                if node.get("glyph") not in self.icons:
                    rep.err(path, f"glyph={node.get('glyph')!r} 不在 icons.json")
            if ntype == "switch":
                if not is_int(node.get("w")):
                    node["w"] = 44
                if not is_int(node.get("h")):
                    node["h"] = 24
            if ntype == "chart":
                src = node.get("source")
                if not isinstance(src, str):
                    rep.err(path, "chart 要 source=<binding key>")
                else:
                    key = src[6:] if src.startswith("state:") else src
                    if key not in self.bindings:
                        rep.err(path, f"chart source={key!r} 不在 bindings.json")
                    elif (self.bindings.get(key) or {}).get("type") in ("str", "items"):
                        rep.err(path, f"chart source={key!r} 唔係數值 key")
                if "points" in node and (not is_int(node["points"]) or node["points"] < 2):
                    rep.err(path, "chart points 要 >=2 整數")
            if ntype == "list":
                key = node.get("items")
                if not isinstance(key, str):
                    rep.err(path, "list 要 items=<provider>")
                elif key not in self.bindings:
                    rep.err(path, f"list items={key!r} 不在 bindings.json")
                elif (self.bindings.get(key) or {}).get("type") != "items":
                    rep.err(path, f"list items={key!r} 唔係 type=items")
                if "row_h" in node and (not is_int(node["row_h"]) or node["row_h"] < 16):
                    rep.err(path, "list row_h 要 >=16 的整數")

            # style token
            style = node.get("style") or {}
            if not isinstance(style, dict):
                rep.err(path, "style 要係物件")
                style = {}
            for ck in ("bg", "border_color", "text_color", "color"):
                if ck in style and parse_color(self.theme, style[ck]) is None:
                    rep.err(path, f"style.{ck}={style[ck]!r} 不是 theme token／0xRRGGBB")
            for rk in ("radius",):
                if rk in style and parse_radius(self.theme, style[rk]) is None:
                    rep.err(path, f"style.{rk}={style[rk]!r} 不是 theme radius／整數")
            if "color" in node and parse_color(self.theme, node["color"]) is None:
                rep.err(path, f"color={node['color']!r} 不是 theme token／0xRRGGBB")
            if "track" in node and parse_color(self.theme, node["track"]) is None:
                rep.err(path, f"track={node['track']!r} 不是 theme token")
            if "knob" in node and parse_color(self.theme, node["knob"]) is None:
                rep.err(path, f"knob={node['knob']!r} 不是 theme token")

            # 綁定／行為
            self._check_bind(node.get("bind"), path)
            for ak in ("on_change", "on_press", "on_confirm"):
                if ak not in node:
                    continue
                spec = node[ak]
                if isinstance(spec, list) or (isinstance(spec, dict) and "cmd" in spec):
                    self._check_cmd_spec(spec, path, ak)
                    continue
                if isinstance(spec, str):
                    if spec not in self.actions:
                        rep.err(path, f"{ak}={spec!r} 不在 actions.json")
                elif isinstance(spec, dict):
                    name = spec.get("action")
                    arg = spec.get("arg")
                    if name not in self.actions:
                        rep.err(path, f"{ak}.action={name!r} 不在 actions.json")
                    elif name == "page.enter":
                        if arg is None and ntype == "list":
                            pass          # list row：arg 由 item.id 帶
                        elif isinstance(arg, str) and arg.startswith("var:"):
                            if not self._state_var_ok(arg[4:]):
                                rep.err(path, f"{ak}.arg var:{arg[4:]} 唔在 state-keys.json class=value")
                        elif not isinstance(arg, str) or not arg:
                            rep.err(path, f"{ak} page.enter 要 arg=page id")
                        else:
                            # 頁面可能仲未載入（home 通常第一個）→ 全部載完先驗
                            self._pending_page_args.append((path, ak, arg))
                    elif arg is not None and not isinstance(arg, str):
                        rep.err(path, f"{ak}.arg 要係字串")
                    elif isinstance(arg, str) and arg.startswith("var:") and not self._state_var_ok(arg[4:]):
                        rep.err(path, f"{ak}.arg var:{arg[4:]} 唔在 state-keys.json class=value")
                else:
                    rep.err(path, f"{ak} 要係字串或 {{action,arg}}")

            # page timers（靜態 housekeeping；動態時間交 provider／behavior）
            timers = page.get("timers")
            if timers is not None:
                if not isinstance(timers, list) or len(timers) > 8:
                    rep.err(path, "timers 要係 array（≤8）")
                else:
                    for ti, tm in enumerate(timers):
                        if not isinstance(tm, dict):
                            rep.err(path, f"timers[{ti}] 要 object")
                            continue
                        every = tm.get("every")
                        after = tm.get("after")
                        ms = every if isinstance(every, int) else after
                        if not isinstance(ms, int) or ms < 50:
                            rep.err(path, f"timers[{ti}] every/after 要整數 ≥50 ms")
                        act = tm.get("action")
                        if not isinstance(act, str) or act not in self.actions:
                            rep.err(path, f"timers[{ti}].action={act!r} 不在 actions.json")
                        if "arg" in tm:
                            if not isinstance(tm["arg"], str):
                                rep.err(path, f"timers[{ti}].arg 要字串")
                            elif tm["arg"].startswith("var:") and not self._state_var_ok(tm["arg"][4:]):
                                rep.err(path, f"timers[{ti}].arg var:{tm['arg'][4:]} 唔在 state-keys.json class=value")

            # 幾何越界 + label 爆框
            w = node.get("w")
            h = node.get("h")
            # 可滾動容器嘅子項可以延伸出容器（設計稿用 scroll:true 做清單）；
            # 0×0 嘅離屏裝飾（例如 home mode_card 漸層）唔算可見內容。
            if is_int(w) and is_int(h) and not allow_overflow and not (w == 0 and h == 0):
                if x < 0 or y < 0:
                    rep.err(path, f"位置 x={x} y={y} 超出父容器")
                if x + w > pw or y + h > ph:
                    rep.err(path, f"({x},{y},{w},{h}) 超出父容器 {pw}×{ph}")
            if ntype == "label" and node.get("text") and role in self.fonts:
                adv = self.fonts[role].measure(node["text"])
                if is_int(w) and adv > w:
                    rep.warn(path, f"文字量到 {adv}px 寬，超過節點 w={w}")
                elif is_int(w) and node.get("x", 0) + adv > pw:
                    rep.err(path, f"文字量到 {adv}px，x={x} 起會爆出父寬 {pw}")

            for child in node.get("children") or []:
                walk(child, w if is_int(w) else pw, h if is_int(h) else ph,
                     f"{path}/{child.get('id') or child.get('type')}", depth + 1,
                     allow_overflow or node.get("scroll") is True)

        for i, child in enumerate(root.get("children") or []):
            walk(child, W or 320, H or 240,
                 f"root/{child.get('id') or child.get('type')}", 0)

        # 覆蓋率：所有 label 文字。bin 字型看 BinFont；theme 數字角色看 LVGL Montserrat C。
        for txt, role in texts:
            if not txt:
                continue
            if role in self.fonts:
                font = self.fonts[role]
                for ch in txt:
                    if ch in ("\n",):
                        continue
                    if not font.has_char(ch):
                        rep.err(where, f"字型 {role} 缺字 U+{ord(ch):04X} {ch!r}（會變方塊）")
            elif role in (self.theme.get("fonts") or {}):
                size = self.theme["fonts"][role]
                if isinstance(size, int) and not isinstance(size, bool):
                    chars = montserrat_chars(size)
                    if chars is not None:
                        for ch in txt:
                            if ch in ("\n",):
                                continue
                            if ord(ch) not in chars:
                                rep.err(where, f"字型 {role}（Montserrat {size}）缺字 U+{ord(ch):04X} {ch!r}（會變方塊）")
        # icon 覆蓋率
        icon_font = self.fonts.get("icon")
        if icon_font:
            for name, cp in self.icons.items():
                if not icon_font.has_char(chr(cp)):
                    rep.warn(where, f"icons.json:{name} U+{cp:04X} 不在 icon 字型（真機會方塊）")

        # nav
        nav = page.get("nav") or []
        if not isinstance(nav, list):
            rep.err(where, "nav 要係 array")
            nav = []
        for i, item in enumerate(nav):
            if not isinstance(item, dict):
                rep.err(f"{where}:nav[{i}]", "要係物件")
                continue
            if item.get("id") not in node_ids:
                rep.err(f"{where}:nav[{i}]", f"id={item.get('id')!r} 不在 widget 樹")
            if item.get("kind") not in NAV_KINDS:
                rep.err(f"{where}:nav[{i}]", f"kind={item.get('kind')!r} 未知")
            if "action" in item and item["action"] not in self.actions:
                rep.err(f"{where}:nav[{i}]", f"action={item['action']!r} 不在 actions.json")

        # update
        upd = page.get("update") or {}
        if not isinstance(upd, dict):
            rep.err(where, "update 要係物件")
        elif "every" in upd and (not is_int(upd["every"]) or upd["every"] <= 0):
            rep.err(where, f"update.every={upd['every']!r} 要係正整數")

    def _check_bind(self, bind, path: str) -> None:
        if bind is None:
            return
        if not isinstance(bind, dict):
            self.rep.err(path, "bind 要係物件")
            return
        for field, spec in bind.items():
            if field not in ("text", "checked", "value", "items"):
                self.rep.err(path, f"bind.{field} 未知（可用 text／checked／value／items）")
                continue
            if isinstance(spec, str):
                if spec.startswith("var:"):
                    if not self._state_var_ok(spec[4:]):
                        self.rep.err(path, f"bind.{field}={spec!r} 唔係 NCSTATE class=value 變量")
                    continue
                m = STATE_RE.match(spec)
                if not m:
                    self.rep.err(path, f"bind.{field}={spec!r} 唔係 'state:<key>'")
                    continue
                if m.group(1) not in self.bindings:
                    self.rep.err(path, f"bind.{field} 的 key {m.group(1)!r} 不在 bindings.json")
            elif isinstance(spec, dict):
                fmt = spec.get("fmt")
                args = spec.get("args")
                if not isinstance(fmt, str) or not isinstance(args, list):
                    self.rep.err(path, f"bind.{field} 物件要 {{fmt,args}}")
                    continue
                n = fmt.count("%s")
                if n != len(args):
                    self.rep.err(path, f"bind.{field}.fmt 有 {n} 個 %s，但 args {len(args)} 個")
                for a in args:
                    if isinstance(a, str) and a.startswith("var:"):
                        if not self._state_var_ok(a[4:]):
                            self.rep.err(path, f"bind.{field}.args {a!r} 唔在 state-keys.json class=value")
                        continue
                    m = STATE_RE.match(str(a))
                    if not m or m.group(1) not in self.bindings:
                        self.rep.err(path, f"bind.{field}.args {a!r} 不在 bindings.json")
            else:
                self.rep.err(path, f"bind.{field} 要係字串或 {{fmt,args}}")

    # ── 對外 ──

    @property
    def ok(self) -> bool:
        return not self.rep.errors

    def fonts_summary(self) -> list[str]:
        out = []
        for role, f in self.fonts.items():
            shadowed = "".join(chr(c) for c in sorted(f.shadowed))
            out.append(
                f"{role}: {f.path.name} {f.size}px lineH={f.line_height} "
                f"ascent={f.ascent} descent={f.descent} bpp={f.bpp} "
                f"cmap={len(f._code_to_gid)} usable={len(f._lvgL_gid)} "
                f"shadowed={shadowed!r} missing={sorted(f.missing)}"
            )
        return out

    def check_osd(self) -> None:
        """osd.json：位置／大小／欄位／顏色 token（設計資料，runtime 熱載入）。"""
        p = self.ui_dir / "osd.json"
        if not p.exists():
            return
        try:
            doc = json.loads(p.read_text(encoding="utf-8"))
        except json.JSONDecodeError as e:
            self.rep.err("osd.json", f"不是合法 JSON：{e}")
            return
        if not isinstance(doc, dict):
            self.rep.err("osd.json", "要係 object")
            return
        for k in ("x", "y", "w", "h"):
            v = doc.get(k, {"x": 0, "y": 0, "w": 320, "h": 18}[k])
            if not is_int(v) or v < 0:
                self.rep.err("osd.json", f"{k} 要係 >=0 整數")
        if doc.get("align", "top") not in ("top", "bottom"):
            self.rep.err("osd.json", "align 只可以 top／bottom")
        for k in ("bg", "fg"):
            v = doc.get(k)
            if v is not None:
                self._check_color_token("osd.json", k, v)
        fields = doc.get("fields", ["heap", "bright", "fps"])
        if not isinstance(fields, list) or not fields:
            self.rep.err("osd.json", "fields 要係非空 array")
        else:
            for f in fields:
                if f not in ("heap", "bright", "fps"):
                    self.rep.err("osd.json", f"fields 有不支援項 {f!r}（heap／bright／fps）")
        if "bars" in doc and not isinstance(doc["bars"], bool):
            self.rep.err("osd.json", "bars 要 bool")
        colors = doc.get("bar_colors", ["success", "warning", "primary"])
        if not isinstance(colors, list) or not colors:
            self.rep.err("osd.json", "bar_colors 要係非空 array")
        else:
            for i, c in enumerate(colors):
                self._check_color_token("osd.json", f"bar_colors[{i}]", c)
        pre = doc.get("prefix", "OSD")
        if not isinstance(pre, str) or len(pre) > 15:
            self.rep.err("osd.json", "prefix 要係字串（<=15）")

    def _check_color_token(self, path: str, key: str, v) -> None:
        if not isinstance(v, str):
            self.rep.err(path, f"{key} 要係 token 或 0xRRGGBB 字串")
            return
        if v.startswith("0x"):
            try:
                int(v, 16)
            except ValueError:
                self.rep.err(path, f"{key}={v!r} 唔係合法 0xRRGGBB")
        elif parse_color(self.theme, v) is None:
            self.rep.err(path, f"{key}={v!r} 唔在 theme colors")

    def baseline(self) -> dict:
        files = ["project.json", "ui.json", "theme.json", "icons.json", "actions.json", "bindings.json", "osd.json"]
        files += [f for f in ("theme_dark.json",) if (self.ui_dir / f).exists()]
        # 用 posix 分隔符：baseline.json 係跨機共用的，Windows 的 "pages\\x.json" 同
        # mac／Linux 的 "pages/x.json" 會被當成兩個唔同 key → 每頁都「漂移」（2026-12-07 實測）。
        files += [p.relative_to(self.ui_dir).as_posix()
                  for p in sorted((self.ui_dir / "pages").glob("*.json"))]
        return {
            "version": 1,
            "theme": {"id": self.theme.get("id"), "version": self.theme.get("version")},
            "display": self.project.get("display"),
            "pages": sorted(self.pages),
            "files": {f: sha256(self.ui_dir / f) for f in files if (self.ui_dir / f).exists()},
            "fonts": {
                role: {
                    "file": f.path.name,
                    "sha256": sha256(f.path),
                    "size": f.size,
                    "line_height": f.line_height,
                    "ascent": f.ascent,
                    "descent": f.descent,
                    "bpp": f.bpp,
                    "codepoints": len(f._code_to_gid),
                }
                for role, f in self.fonts.items()
            },
        }


def cmd_check(ui: UiDesign, as_json: bool) -> int:
    rep = ui.rep
    if as_json:
        print(json.dumps(
            {
                "outcome": "pass" if ui.ok else "fail",
                "errors": rep.errors,
                "warnings": rep.warnings,
                "notes": rep.notes,
                "pages": sorted(ui.pages),
                "fonts": ui.fonts_summary(),
            },
            ensure_ascii=False, indent=2,
        ))
    else:
        for e in rep.errors:
            print(f"ERROR {e}")
        for w in rep.warnings:
            print(f"WARN  {w}")
        for n in rep.notes:
            print(f"note  {n}")
        print(
            f"\n{'PASS' if ui.ok else 'FAIL'} — "
            f"{len(ui.pages)} page(s), {len(rep.errors)} error(s), {len(rep.warnings)} warning(s)"
        )
    return 0 if ui.ok else 1


def cmd_fonts(ui: UiDesign) -> int:
    for line in ui.fonts_summary():
        print(line)
    return 0 if ui.ok else 1


def cmd_baseline(ui: UiDesign) -> int:
    if not ui.ok:
        cmd_check(ui, as_json=False)
        print("\n有 error：唔准寫 baseline（先修好設計）。")
        return 1
    data = ui.baseline()
    path = ui.ui_dir / "baseline.json"
    path.write_text(json.dumps(data, ensure_ascii=False, indent=2) + "\n", encoding="utf-8")
    print(f"已寫 {path.relative_to(ROOT)}（{len(data['files'])} 檔、{len(data['fonts'])} 字型）")
    return 0


def cmd_check_baseline(ui: UiDesign) -> int:
    rep = ui.rep
    path = ui.ui_dir / "baseline.json"
    if not path.exists():
        print(f"ERROR {path.relative_to(ROOT)} 不存在；先跑 `ui_spec.py baseline`")
        return 1
    old = json.loads(path.read_text(encoding="utf-8"))
    new = ui.baseline()
    changed = [k for k, v in new["files"].items() if old.get("files", {}).get(k) != v]
    removed = [k for k in old.get("files", {}) if k not in new["files"]]
    added = [k for k in new["files"] if k not in old.get("files", {})]
    font_drift = [
        r for r, v in new["fonts"].items()
        if (old.get("fonts", {}).get(r) or {}).get("sha256") != v["sha256"]
    ]
    drift = changed + added + [f"-{r}" for r in removed] + [f"font:{r}" for r in font_drift]
    if drift:
        for d in drift:
            print(f"DRIFT {d}")
        print("\n設計檔有漂移：確認改動係咪想要；係就重跑 `python3 tools/ui_spec.py baseline`。")
        return 1
    print(f"baseline OK（{len(new['files'])} 檔、{len(new['fonts'])} 字型同 baseline 一致）")
    return 0 if ui.ok else 1


def main(argv: list[str] | None = None) -> int:
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("command", nargs="?", default="check",
                    choices=["check", "fonts", "baseline", "check-baseline"])
    ap.add_argument("--ui-dir", default=str(DEFAULT_UI_DIR), help="設計目錄（預設 firmware/components/ui/lvgl/）")
    ap.add_argument("--json", action="store_true", help="機器可讀輸出（check）")
    args = ap.parse_args(argv)

    ui_dir = Path(args.ui_dir)
    if not ui_dir.is_absolute():
        # 文件寫法 `--ui-dir web_tools/ui_design`（相對 repo root）；唔 resolve 的話
        # baseline 寫入／relative_to(ROOT) 會失敗（2027-01-02 實測）。
        ui_dir = ROOT / ui_dir
    ui = UiDesign(ui_dir)
    if args.command == "check":
        return cmd_check(ui, args.json)
    if args.command == "fonts":
        return cmd_fonts(ui)
    if args.command == "baseline":
        return cmd_baseline(ui)
    return cmd_check_baseline(ui)


if __name__ == "__main__":
    raise SystemExit(main())
