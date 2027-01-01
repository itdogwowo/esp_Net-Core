"use strict";
/* WebMaster 檔案頁 — LVGL .bin 字型直接解讀器。
 *
 * 用既有 78-lvfont.js 的 BinFont 解析器（同 LVGL 模擬器同一份），但唔只俾
 * 模擬器用：喺「檔案」按 /ui/fonts/*.bin 就即時顯示 header、cmap、每個
 * codepoint，並用裝置目前 /ui/pages/*.json 的 literal label 檢查缺字。
 * 只做 display／唯讀；寫回 .bin 仍然由原檔編輯器／工具負責。
 */
(function () {
  const ROLE_BY_FILE = {
    "zh_hant_16.bin": "zh",
    "zh_hant_12.bin": "zh_s",
    "icons_16.bin": "icon",
  };
  const ROLE_LABEL = { zh: "中文主字型（zh）", zh_s: "中文細字型（zh_s）", icon: "圖示字型（icon）" };
  let seq = 0;
  let activePath = null;

  function byId(id) { return document.getElementById(id); }

  function addChip(parent, label, value) {
    const el = document.createElement("span");
    el.className = "chip";
    el.appendChild(document.createTextNode(label + " "));
    const b = document.createElement("b");
    b.textContent = String(value);
    el.appendChild(b);
    parent.appendChild(el);
    return el;
  }

  function addMessage(parent, text, cls) {
    const p = document.createElement("p");
    p.className = cls || "hint";
    p.textContent = text;
    parent.appendChild(p);
    return p;
  }

  async function getJSON(url) {
    const r = await fetch(url, { cache: "no-store" });
    if (!r.ok) throw new Error(`${url}: HTTP ${r.status}`);
    return r.json();
  }

  // 同 ui_spec.py 的 literal label 覆蓋規則一致：只計 type=label.text，
  // role = node.font（缺省 zh）；動態 binding 的 runtime 值無法離線預知，會註明。
  async function scanUsage(role, token) {
    const j = await getJSON("/api/manifest");
    const files = Object.keys((j && j.data) || {})
      .filter((p) => p.startsWith("/ui/pages/") && p.endsWith(".json")).sort();
    const used = new Map();
    const errors = [];
    let labels = 0;
    for (const file of files) {
      let r = null;
      // WebMaster 嘅 NC4 link 同 status polling 共用；大檔偶發 504，retry 幾次。
      for (let attempt = 0; attempt < 5; attempt++) {
        if (attempt) await new Promise((resolve) => setTimeout(resolve, 250 + attempt * 150));
        if (token !== seq) return null;
        r = await fetch("/api/file?path=" + encodeURIComponent(file), { cache: "no-store" });
        if (r.ok) break;
      }
      if (!r.ok) {
        errors.push(`${file.replace("/ui/pages/", "")} HTTP ${r.status}`);
        continue;
      }
      const doc = JSON.parse(await r.text());
      const walk = (node) => {
        if (!node || typeof node !== "object") return;
        if (Array.isArray(node)) { node.forEach(walk); return; }
        if (node.type === "label" && typeof node.text === "string" &&
            (node.font || "zh") === role) {
          labels++;
          for (const ch of node.text) {
            if (ch === "\n" || ch === "\r") continue;
            const cp = ch.codePointAt(0);
            let item = used.get(cp);
            if (!item) {
              item = { ch, places: new Set() };
              used.set(cp, item);
            }
            item.places.add(file.replace("/ui/pages/", ""));
          }
        }
        if (Array.isArray(node.children)) node.children.forEach(walk);
      };
      if (token !== seq) return null;
      walk(doc.root);
    }
    return { used, files, labels, errors };
  }

  function describeCodepoint(font, cp) {
    const ch = String.fromCodePoint(cp);
    const gid = font.glyphId(cp);
    const g = gid ? font.glyph(cp) : null;
    if (!gid && font._codeToGlyph.has(cp)) {
      return `✗ U+${cp.toString(16).toUpperCase().padStart(4, "0")}「${ch}」cmap 被前面 subtable 遮蔽（union 有、LVGL lookup=0；真機會缺字方塊）`;
    }
    if (!gid) return `✗ U+${cp.toString(16).toUpperCase().padStart(4, "0")}「${ch}」唔在 cmap（真機會缺字方塊）`;
    let line = `✓ U+${cp.toString(16).toUpperCase().padStart(4, "0")}「${ch}」gid=${gid}`;
    if (g) line += ` advance=${g.adv} bbox=${g.w}×${g.h} ofs=(${g.ofsX},${g.ofsY})`;
    return line;
  }

  function renderHeader(font, role, path) {
    const meta = byId("fontInspectorMeta");
    if (meta) meta.textContent = `${role ? ROLE_LABEL[role] : "未識別角色"} · ${font.size}px`;
    const summary = byId("fontInspectorSummary");
    if (!summary) return;
    summary.replaceChildren();
    addChip(summary, "version", font.version);
    addChip(summary, "bpp", font.bpp);
    addChip(summary, "lineHeight", font.lineHeight);
    addChip(summary, "ascent", font.ascent);
    addChip(summary, "descent", font.descent);
    addChip(summary, "glyphCount", font.glyphCount);
    addChip(summary, "cmap", font._codeToGlyph.size);
    addChip(summary, "usable", font._lvgLCodeToGlyph.size);
    addChip(summary, "shadowed", font.shadowed.size);
    addChip(summary, "compression", font.compressionId);
    addChip(summary, "bytes", font.bytes.length);
    const note = document.createElement("p");
    note.className = "hint";
    note.textContent = `已直接解讀 ${path}（LVGL binfont v${font.version}，no-compress）。`;
    summary.appendChild(note);
  }

  function renderGlyphList(font) {
    const list = byId("fontGlyphList");
    if (!list) return;
    list.replaceChildren();
    const cps = Array.from(font._codeToGlyph.keys()).sort((a, b) => a - b);
    for (const cp of cps) {
      const item = document.createElement("span");
      item.className = "chip";
      item.title = `U+${cp.toString(16).toUpperCase().padStart(4, "0")}`;
      item.textContent = `${String.fromCodePoint(cp)} U+${cp.toString(16).toUpperCase().padStart(4, "0")}`;
      list.appendChild(item);
    }
    const sum = byId("fontGlyphCount");
    if (sum) sum.textContent = String(cps.length);
  }

  async function renderCoverage(font, role, token) {
    const box = byId("fontInspectorCoverage");
    if (!box) return;
    box.replaceChildren();
    if (!role) {
      addMessage(box, "未識別字型角色（檔名唔係 zh_hant_16.bin／zh_hant_12.bin／icons_16.bin）：已解出 cmap，但不比較頁面用字。");
      return;
    }
    addMessage(box, "掃描裝置 /ui/pages/*.json 的 literal label.text…");
    let usage;
    try {
      usage = await scanUsage(role, token);
    } catch (e) {
      addMessage(box, "掃描用字失敗：" + e.message, "hint");
      return;
    }
    if (!usage || token !== seq) return;
    box.replaceChildren();
    const missing = Array.from(usage.used.entries())
      .filter(([cp]) => font.glyphId(cp) === 0)
      .sort((a, b) => a[0] - b[0]);
    const usedLine = document.createElement("p");
    usedLine.className = "hint";
    usedLine.textContent = `已掃描 ${usage.files.length - usage.errors.length}/${usage.files.length} 個 pages、${usage.labels} 個 ${role} literal label：` +
      `${usage.used.size} 個 unique 字元，缺 ${missing.length} 個。` +
      "（只計 literal；runtime state binding／動態文字不在內）";
    box.appendChild(usedLine);
    if (usage.errors.length) {
      addMessage(box, `⚠ 有檔暂时讀唔到（已 retry）：${usage.errors.join("、")}；以下缺字結果只覆蓋成功讀到嘅頁。`);
    }
    if (missing.length === 0) {
      addMessage(box, "✓ 目前頁面 literal label 全部有 glyph，冇缺字。");
      return;
    }
    const title = document.createElement("p");
    title.style.cssText = "margin:8px 0 4px;font-weight:600;color:#f59e0b";
    title.textContent = `⚠ 使用中但 LVGL lookup 搵唔到（cmap 冇／被遮蔽；真機會畫方塊）：${missing.length} 個`;
    box.appendChild(title);
    const row = document.createElement("div");
    row.style.cssText = "display:flex;flex-wrap:wrap;gap:4px";
    for (const [cp, item] of missing) {
      const c = document.createElement("span");
      c.className = "chip";
      c.style.cssText = "border-color:#f59e0b";
      c.textContent = `${item.ch === " " ? "␠" : item.ch} U+${cp.toString(16).toUpperCase().padStart(4, "0")} · ${Array.from(item.places).join(",")}`;
      c.title = Array.from(item.places).join("\n");
      row.appendChild(c);
    }
    box.appendChild(row);
  }

  function bindSearch(font) {
    const input = byId("fontGlyphSearch");
    const result = byId("fontGlyphResult");
    if (!input || !result) return;
    input.value = "";
    result.textContent = "輸入字、U+4E2D 或 0x4e2d";
    input.oninput = () => {
      const q = input.value.trim();
      if (!q) { result.textContent = "輸入字、U+4E2D 或 0x4e2d"; return; }
      let cp;
      if (/^U\+?[0-9a-f]{2,6}$/i.test(q)) cp = parseInt(q.replace(/^U\+?/i, ""), 16);
      else if (/^0x[0-9a-f]{1,6}$/i.test(q)) cp = parseInt(q.slice(2), 16);
      else cp = q.codePointAt(0);
      if (!Number.isFinite(cp) || cp < 0 || cp > 0x10ffff) {
        result.textContent = "無效碼點";
        return;
      }
      result.textContent = describeCodepoint(font, cp);
    };
  }

  async function open(path) {
    const token = ++seq;
    try {
      const r = await fetch("/api/file?path=" + encodeURIComponent(path), { cache: "no-store" });
      if (!r.ok) {
        let msg = `HTTP ${r.status}`;
        try { const j = await r.json(); msg = JSON.stringify(j.detail ?? j); } catch (_) { /* */ }
        throw new Error(msg);
      }
      const buffer = await r.arrayBuffer();
      if (token !== seq) return;
      if (!window.LVFontLib || !window.LVFontLib.BinFont) {
        throw new Error("字型解析器（78-lvfont.js）未載入");
      }
      const base = path.split("/").pop() || "font.bin";
      const font = new window.LVFontLib.BinFont(buffer, base);
      activePath = path;
      const role = ROLE_BY_FILE[base.toLowerCase()] || null;
      byId("fileBrowser").classList.add("hidden");
      byId("editorCard").classList.add("hidden");
      byId("fontInspectorCard").classList.remove("hidden");
      byId("fontInspectorTitle").textContent = path;
      renderHeader(font, role, path);
      renderGlyphList(font);
      bindSearch(font);
      await renderCoverage(font, role, token);
    } catch (e) {
      toast(`字型解讀失敗：${e.message}`, "err", 7000);
    }
  }

  function hide(showBrowser) {
    seq++;
    activePath = null;
    const card = byId("fontInspectorCard");
    if (card) card.classList.add("hidden");
    if (showBrowser) {
      const browser = byId("fileBrowser");
      if (browser) browser.classList.remove("hidden");
    }
  }

  function canOpen(path) {
    return typeof path === "string" && /\.bin$/i.test(path) && !!window.LVFontLib;
  }

  window.FontBinViewer = Object.freeze({ canOpen, open, hide });

  const closeBtn = byId("btnCloseFontInspector");
  if (closeBtn) closeBtn.onclick = () => hide(true);
  const dlBtn = byId("btnFontInspectorDownload");
  if (dlBtn) dlBtn.onclick = () => { if (activePath) downloadFile(activePath); };
})();
