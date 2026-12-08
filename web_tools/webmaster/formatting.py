#!/usr/bin/env python3
"""NC4 文字檔格式化（server 側的唯一實作）。

為咩放呢度而唔係純喺瀏覽器？
- **一份真相**：`web_tools/webmaster/static/app.js` 嘅「格式化」同呢度要同意；有 host test
  鎖住（tests/test_format.py）。UI 會用 server 格式化的結果為準。
- **唔整爛編號**：config 檔案由人睇，`{"a":1}` 同 `{"a": 1}` 都合法，
  但重寫成 2 空格＋尾端換行可以令 diff 乾淨。
- **唔吞資料**：parse 失敗直接報錯（帶行／欄），**唔會**回原文——唔好俾 UI
  以為「格式化成功」而覆蓋壞內容。

支援：`.json`（嚴格 JSON）同 `.jsonc`／`.ndjson` 之類暫不支援；其他副檔名一律
`unsupported`，由 UI 提示（唔會靜靜改壞）。

排版風格（用家 2026-12-08 定案）「摺得落就摺」：
- object 的所有成員如果可以擠成一行（巢狀 object 一齊 inline）而且唔超過
  `INLINE_MAX` → `{`／`}` 各自一行、**成員擠同一行**：
  `"baudrate": 80000000,"phase": 0,"polarity": 0,"GPIO": {"sck": 21,"miso": -1,"data": [14]},"host": -1`
- 唔摺得就一員一行，個別成員的值再自己遞歸摺（所以由外到內都會摺）
- **array-of-object 一定一項一行**（`"tasks": [`／`"list": [` 每項各自多行）；
  scalar array → 一行 `[0,1]`（逗號後唔加空格；key 同值之間仍然 `: `）
- 一行超過 `INLINE_MAX = 240` 欄就唔摺（寧願多行，唔好出超長行）
"""
from __future__ import annotations

import json

SUPPORTED_EXTS = (".json",)

# 裝置 FAT 寫入係 4 KB chunk：格式化後唔應該急升（防呆上限）
MAX_INPUT = 1024 * 1024


class FormatError(ValueError):
    def __init__(self, msg: str, line: int = 0, col: int = 0):
        super().__init__(msg)
        self.line = line
        self.col = col


def supports(path: str) -> bool:
    return str(path).lower().endswith(SUPPORTED_EXTS)


# 最內層「一行過」的行寬上限（字元）。超過就照多行——唔好出 200 欄的長龍。
INLINE_MAX = 240


def _scalar(v) -> str:
    """一個 scalar 的 JSON 文字（字串唔 escape 中文，同 json.dumps 預設一致）。"""
    return json.dumps(v, ensure_ascii=False)


def _inline_text(v):
    """v 可唔可以「完全單行」（巢狀一齊擠）？可以就回文字，唔可以回 None。

    唔准摺的情況：array-of-object（`"tasks": [{…}]`）。用家 2026-12-08 的例子：
    `"tasks": [` 每項各自多行；但 SPI list 入面每個 dict 就摺成一行、`GPIO` 直接
    `{"sck": 21,"miso": -1,"data": [14]}` 擠埋一齊——所以係「dict 摺、array-of-dict 唔摺」。
    """
    if isinstance(v, dict):
        parts = []
        for k, x in v.items():
            t = _inline_text(x)
            if t is None:
                return None
            parts.append(f"{_scalar(k)}: {t}")
        return "{" + ",".join(parts) + "}"
    if isinstance(v, list):
        parts = []
        for x in v:
            if isinstance(x, dict):
                return None               # array-of-object 唔摺（要一項一行）
            t = _inline_text(x)
            if t is None:
                return None
            parts.append(t)
        return "[" + ",".join(parts) + "]"
    return _scalar(v)


def _dump(v, indent: int, unit: str, sort_keys: bool = False) -> str:
    """自己排版（唔用 json.dumps(indent=…)）：唯一分別係最內層壓成一行。"""
    pad = unit * indent
    if isinstance(v, dict):
        if not v:
            return "{}"
        items = sorted(v.items(), key=lambda kv: kv[0]) if sort_keys else list(v.items())
        # 試吓全部成員摺成一行（巢狀 object 一齊 inline；array-of-object 唔摺）。
        inl = [_inline_text(x) for _, x in items]
        if all(t is not None for t in inl):
            body = ",".join(f"{_scalar(k)}: {t}" for (k, _), t in zip(items, inl))
            if len(unit * (indent + 1) + body) <= INLINE_MAX:
                return "{\n" + unit * (indent + 1) + body + "\n" + pad + "}"
        parts = [unit * (indent + 1) + f"{_scalar(k)}: {_dump(x, indent + 1, unit, sort_keys)}"
                 for k, x in items]
        return "{\n" + ",\n".join(parts) + "\n" + pad + "}"
    if isinstance(v, list):
        if not v:
            return "[]"
        if all(not isinstance(x, (dict, list)) for x in v):
            one = "[" + ",".join(_scalar(x) for x in v) + "]"
            if len(pad) + len(one) <= INLINE_MAX:
                return one
        parts = [unit * (indent + 1) + _dump(x, indent + 1, unit, sort_keys) for x in v]
        return "[\n" + ",\n".join(parts) + "\n" + pad + "]"
    return _scalar(v)


def dump_json(value, indent: int = 2, sort_keys: bool = False) -> str:
    """value → 排版好的多行 JSON（最內層一行過），末尾唔加換行。"""
    unit = " " * max(1, int(indent))
    return _dump(value, 0, unit, sort_keys)


def format_text(path: str, text: str, indent: int = 2, sort_keys: bool = False) -> dict:
    """格式化 JSON 文字。回 `{changed, text, bytes_in, bytes_out}`。

    raise FormatError：副檔名唔支援／太大／JSON 壞（帶 line、col，1-based）。
    """
    if not supports(path):
        raise FormatError("只支援 JSON")
    if len(text.encode("utf-8")) > MAX_INPUT:
        raise FormatError("檔案太大（>1 MiB），唔喺瀏覽器格式化")
    try:
        value = json.loads(text)
    except json.JSONDecodeError as e:
        raise FormatError(e.msg, line=e.lineno, col=e.colno) from None
    out = dump_json(value, indent=indent, sort_keys=sort_keys) + "\n"
    return {
        "changed": out != text,
        "text": out,
        "bytes_in": len(text.encode("utf-8")),
        "bytes_out": len(out.encode("utf-8")),
    }
