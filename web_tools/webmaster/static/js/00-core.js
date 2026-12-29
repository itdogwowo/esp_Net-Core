/* ESP WebMaster — 核心：狀態、格式化、toast、fetch 包裝
 * 所有模組共用的最小底層；呢個一定係第一個載入。
 *
 * 載入次序由 static/index.html 的 <script> 決定；全部係傳統 script（唔用 module），
 * 所以唔需要 build step，直接用 file／http 都跑得。
 */
"use strict";

/* ESP WebMaster — mp_Tools 風格外殼；原生 JS，零 build step。
 * 只經 REST/WS 講嘢；NC4 由 Python 側處理。
 */
"use strict";

const $ = (s) => document.querySelector(s);
const $$ = (s) => Array.from(document.querySelectorAll(s));

/* ── JSON 排版（「摺得落就摺」；用家 2026-12-08 定案）──────────────────────────
 * 風格同 server 側 web_tools/webmaster/formatting.py **一模一樣**（IDE 的「格式化」
 * 走 /api/format，仍然以 server 為唯一真相；呢個只係前端顯示用）：
 *   · object 成員可以擠成一行（巢狀 object 一齊 inline）且 ≤ JSON_INLINE_MAX →
 *     `{`／`}` 各自一行、成員擠同一行，例如
 *     `"baudrate": 80000000,"phase": 0,"GPIO": {"sck": 21,"miso": -1},"host": -1`
 *   · 唔摺得就一員一行，成員嘅值再自己遞歸摺（由外到內都會摺）
 *   · array-of-object 一定一項一行（`"tasks": [`／`"list": [`）；scalar array 一行 `[0,1]`
 *   · 一行超過 JSON_INLINE_MAX（140）欄就唔摺
 */
const JSON_INLINE_MAX = 140;

function jsonScalarText(v) {
  return v === undefined ? "null" : JSON.stringify(v);
}

/* v 可唔可以「完全單行」（巢狀一齊擠）？可以就回文字，唔可以回 null。
   唔准摺：array-of-object（`"tasks": [{…}]` 每項各自多行）；但 dict 入面的 dict
   可以 inline（例如 `"GPIO": {"sck": 21,"miso": -1,"data": [14]}`）。 */
function jsonInlineText(v) {
  if (Array.isArray(v)) {
    const parts = [];
    for (const x of v) {
      if (x !== null && typeof x === "object" && !Array.isArray(x)) return null;
      const t = jsonInlineText(x);
      if (t === null) return null;
      parts.push(t);
    }
    return "[" + parts.join(",") + "]";
  }
  if (v !== null && typeof v === "object") {
    const parts = [];
    for (const [k, x] of Object.entries(v)) {
      const t = jsonInlineText(x);
      if (t === null) return null;
      parts.push(jsonScalarText(k) + ": " + t);
    }
    return "{" + parts.join(",") + "}";
  }
  return jsonScalarText(v);
}

function jsonDump(v, indent, unit, sortKeys, inlineMax, minDepth) {
  const pad = unit.repeat(indent);
  if (Array.isArray(v)) {
    if (v.length === 0) return "[]";
    if (v.every((x) => x === null || typeof x !== "object")) {
      const one = "[" + v.map(jsonScalarText).join(",") + "]";
      if (inlineMax > 0 && pad.length + one.length <= inlineMax) return one;
    }
    const parts = v.map((x) => unit.repeat(indent + 1) + jsonDump(x, indent + 1, unit, sortKeys, inlineMax, minDepth));
    return "[\n" + parts.join(",\n") + "\n" + pad + "]";
  }
  if (v !== null && typeof v === "object") {
    let items = Object.entries(v);
    if (items.length === 0) return "{}";
    if (sortKeys) items = items.slice().sort((a, b) => (a[0] < b[0] ? -1 : a[0] > b[0] ? 1 : 0));
    // 試吓全部成員摺成一行（巢狀 object 一齊 inline；array-of-object 唔摺）。
    const inl = items.map(([, x]) => jsonInlineText(x));
    if (inl.every((t) => t !== null)) {
      const body = items.map(([k], i) => jsonScalarText(k) + ": " + inl[i]).join(",");
      if (inlineMax > 0 && indent >= minDepth &&
          (unit.repeat(indent + 1) + body).length <= inlineMax) {
        return "{\n" + unit.repeat(indent + 1) + body + "\n" + pad + "}";
      }
    }
    const parts = items.map(
      ([k, x]) => unit.repeat(indent + 1) + jsonScalarText(k) + ": " +
        jsonDump(x, indent + 1, unit, sortKeys, inlineMax, minDepth),
    );
    return "{\n" + parts.join(",\n") + "\n" + pad + "}";
  }
  return jsonScalarText(v);
}

/* 顯示用：value → 多行 JSON 文字（compact-if-fits）。
 * opts: {indent=2, sortKeys=false, inlineMax=140（0=唔摺）, minDepth=0（幾深先摺）} */
function fmtJson(v, opts) {
  const o = opts || {};
  const unit = " ".repeat(Math.max(1, Number(o.indent) || 2));
  const inlineMax = o.inlineMax === undefined ? JSON_INLINE_MAX : Number(o.inlineMax);
  const minDepth = o.minDepth === undefined ? 0 : Number(o.minDepth);
  return jsonDump(v, 0, unit, !!o.sortKeys, inlineMax, minDepth);
}

const state = {
  connected: false,
  port: null,
  sim: false,
  view: "device",
  cwd: "/",
  file: null,
  dirty: false,
  ws: null,
  logPaused: false,
  logs: [],
  fwFile: null,
  espFile: null,
  artifactPath: "",
  artifactFull: false,
  lastPort: "",
  commands: [],
  logDebug: false,
  manifest: {},
  driveRoot: "",
  drivePath: "/",
  driveFile: null,
  driveDirty: false,
  // IDE
  ideTabs: [],
  ideActive: null,
  ideCM: null,
  ideSilent: false,
  lastSeq: 0,
  session: "",
  device: "",
  switching: false,
};

// ── 格式化 ─────────────────────────────────────────────
function fmtBytes(n) {
  if (n === null || n === undefined || isNaN(n)) return "—";
  n = Number(n);
  if (n < 1024) return `${n} B`;
  if (n < 1024 * 1024) return `${(n / 1024).toFixed(1)} KiB`;
  return `${(n / 1024 / 1024).toFixed(2)} MiB`;
}

function fmtUptime(s) {
  if (s === null || s === undefined) return "—";
  s = Number(s);
  const d = Math.floor(s / 86400), h = Math.floor((s % 86400) / 3600);
  const m = Math.floor((s % 3600) / 60), sec = s % 60;
  if (d) return `${d}d ${h}h`;
  if (h) return `${h}h ${m}m`;
  if (m) return `${m}m ${sec}s`;
  return `${sec}s`;
}

function joinPath(dir, name) {
  if (!name) return dir;
  if (name.startsWith("/")) return name;
  return dir === "/" ? "/" + name : dir.replace(/\/+$/, "") + "/" + name;
}

function baseName(p) {
  return (p || "").replace(/\/+$/, "").split("/").pop() || "/";
}

function hexToBytes(hex) {
  const clean = (hex || "").replace(/[\s:]/g, "");
  if (!clean) return new Uint8Array();
  if (clean.length % 2 || /[^0-9a-fA-F]/.test(clean)) throw new Error("hex 格式錯");
  const out = new Uint8Array(clean.length / 2);
  for (let i = 0; i < out.length; i++) out[i] = parseInt(clean.slice(i * 2, i * 2 + 2), 16);
  return out;
}

function decodeText(buf) {
  if (!buf || !buf.length) return "";
  if (buf.subarray(0, 512).includes(0)) return null;
  try { return new TextDecoder("utf-8", { fatal: true }).decode(buf); }
  catch (_) { return new TextDecoder("utf-8").decode(buf); }
}

// ── toast ──────────────────────────────────────────────
function toast(msg, kind = "ok", ms = 3400) {
  const el = document.createElement("div");
  el.className = "toast";
  el.dataset.kind = kind;
  const ic = document.createElement("span");
  ic.className = "ic";
  ic.textContent = kind === "err" ? "✕" : kind === "warn" ? "!" : "✓";
  const wrap = document.createElement("div");
  const tt = document.createElement("div");
  tt.className = "tt";
  tt.textContent = kind === "err" ? "失敗" : kind === "warn" ? "注意" : "完成";
  const tb = document.createElement("div");
  tb.className = "tb";
  tb.textContent = String(msg ?? "");
  wrap.append(tt, tb);
  el.append(ic, wrap);
  $("#toasts").appendChild(el);
  setTimeout(() => el.remove(), ms);
}

async function api(url, opts = {}) {
  const headers = { "X-Actor": "ui", ...(opts.headers || {}) };
  const r = await fetch(url, { ...opts, headers });
  const ct = r.headers.get("content-type") || "";
  if (!r.ok) {
    let msg = `${r.status} ${r.statusText}`;
    try {
      const j = await r.json();
      msg = typeof j.detail === "string" ? j.detail : JSON.stringify(j.detail ?? j);
    } catch (_) { /* 非 JSON */ }
    if (r.status === 409) setConnected(false);
    throw new Error(msg);
  }
  return ct.includes("application/json") ? r.json() : r;
}
