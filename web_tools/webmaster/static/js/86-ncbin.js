/* ESP WebMaster — NC 機器檔檢視器（.ncst／.ncc）
 *
 * 為什麼要另一個檢視器：`state.ncst`／`names.ncc` 係二進位，IDE 的 `decodeText()`
 * 見到二進位就改成「下載」。但呢啲檔正是最需要「睇一眼」的東西（cache 對唔對、
 * 邊個 key 有值、CRC 過唔過）。所以照 `85-container.js` 同一個模式做一個檢視器：
 * 唔下載、直接列表。
 *
 * 身份由檔頭 magic 決定（NCSTATE／NCSTORE／NCNAMES／NCLAYOUT），唔靠檔名 ——
 * 同 firmware loader 同一條規矩；所以同一個 `.ncst` 可能係快取亦可能係 DB。
 *
 * 依賴：`_el()`／`_kvTable()` 由 `85-container.js` 提供（同一頁、傳統 script）。
 */
"use strict";

// ── NC 機器檔（.ncst / .ncc）檢視 ─────────────────────────────
function isNcBinPath(path) {
  return /\.(ncst|ncc)$/i.test(String(path || ""));
}

async function fetchNcbin(path) {
  const r = await fetch(`/api/ncbin?path=${encodeURIComponent(path)}`);
  if (!r.ok) {
    let msg = `${r.status}`;
    try { const j = await r.json(); msg = JSON.stringify(j.detail ?? j); } catch (_) { /* */ }
    throw new Error(msg);
  }
  const j = await r.json();
  if (!j.ok) throw new Error(JSON.stringify(j));
  return j.data;
}

function _ncBinBadge(text, cls) {
  return _el("span", "ncm-badge" + (cls ? " " + cls : ""), text);
}

function _ncBinIssues(list, cls) {
  const ul = _el("ul", "ncm-issues");
  for (const it of list) {
    const li = _el("li", cls, it);
    ul.appendChild(li);
  }
  return ul;
}

function ideRenderNcbin(c) {
  const box = $("#ideContainer");
  if (!box) return;
  box.innerHTML = "";
  if (!c) { box.appendChild(_el("p", "muted", "冇資料")); return; }

  // ── 頂部狀態 ──
  const head = _el("div", "ncm-head");
  head.appendChild(_ncBinBadge(c.valid ? "✓ 全部驗證通過" : "✗ 有問題",
                               c.valid ? "ok" : "bad"));
  head.appendChild(_ncBinBadge("magic: " + (c.magic || "?")));
  if (c.identity) head.appendChild(_ncBinBadge(c.identity));
  head.appendChild(_ncBinBadge(c.rebuildable ? "可重建（cache）" : "權威（唔可重建）",
                               c.rebuildable ? "" : "warn"));
  if (c.payload_crc_ok !== undefined) {
    head.appendChild(_ncBinBadge(c.payload_crc_ok ? "payload CRC ✓" : "payload CRC ✗",
                                 c.payload_crc_ok ? "ok" : "bad"));
  }
  head.appendChild(_el("span", "grow"));
  box.appendChild(head);

  const f = c.file || {};
  box.appendChild(_el("h2", "ncm-title", f.name || "（未知檔名）"));
  box.appendChild(_el("p", "ncm-desc",
    `${f.path || ""}　·　${fmtBytes(f.size || 0)}　·　sha256 ${String(f.sha256 || "").slice(0, 16)}…`));

  const errs = c.errors || [];
  const warns = c.warnings || [];
  if (errs.length) {
    box.appendChild(_el("div", "ncm-label", `錯誤（${errs.length}）`));
    box.appendChild(_ncBinIssues(errs, "bad"));
  }
  if (warns.length) {
    box.appendChild(_el("div", "ncm-label", `注意（${warns.length}）`));
    box.appendChild(_ncBinIssues(warns, "warn"));
  }

  // ── 信封 ──
  const h = c.header || {};
  const isStore = c.kind === "ncstore";
  box.appendChild(_el("div", "ncm-label", "信封（header）"));
  const envRows = [
    ["ver", h.ver],
    ["header 長度", h.hdr_len ? `${h.hdr_len} B` : undefined],
    ["flags", h.flags],
  ];
  if (isStore) {
    // NCSTORE 借用 flags 做 generation：每次真正寫入 +1（用嚟睇有冇新寫過）。
    envRows.push(["generation（世代：flags = 每次寫入 +1）", h.generation]);
  } else {
    envRows.push(["config 檔數（flags 低 8 bit）", h.n_files]);
  }
  envRows.push(["count", h.count]);
  if (h.steps_sum !== undefined) {
    // NCMODES ver 2：每個 mode 一輪幾多步（時間 = 步數 × frame_interval_ms）
    envRows.push(["steps_sum（所有模式步數合計）", h.steps_sum]);
  }
  if (h.file_fp !== undefined) {
    envRows.push(["file_fp（檔案指紋：快路徑守門）", h.file_fp]);
  }
  if (h.src_hash !== undefined) {
    envRows.push(["src_hash（值集 CRC）", h.src_hash]);
  }
  envRows.push(["payload_len", h.payload_len], ["payload_crc", h.payload_crc]);
  if (h.key !== undefined) envRows.push(["key（mode/map hash）", h.key]);
  if (h.naprog !== undefined) {
    envRows.push(["naprog / njobs / nruns / nvals",
                  `${h.naprog} / ${h.njobs} / ${h.nruns} / ${h.nvals}`]);
    envRows.push(["px", h.px]);
  }
  if (c.value_crc !== undefined) {
    // src_hash_ok === null：呢個格式冇 src_hash 可以對（例：NCSTORE）
    const verdict = c.src_hash_ok === null || c.src_hash_ok === undefined
      ? "（呢個格式冇 src_hash 可對）"
      : c.src_hash_ok ? "✓ 對得上" : "✗ 對唔上";
    envRows.push(["value_crc（重算）", `${c.value_crc}　${verdict}`]);
  }
  box.appendChild(_kvTable(envRows));

  // ── 統計 ──
  const st = c.stats || {};
  if (st.n) {
    box.appendChild(_el("div", "ncm-label", `記錄（${st.n} 筆）`));
    const parts = [];
    for (const [k, v] of Object.entries(st.by_type || {})) parts.push(`${k}×${v}`);
    if (parts.length) box.appendChild(_el("p", "ncm-desc", "型別：" + parts.join("　")));
    const up = [];
    for (const [k, v] of Object.entries(st.by_unit || {})) up.push(`${k}×${v}`);
    if (up.length) box.appendChild(_el("p", "ncm-desc", "unit：" + up.join("　")));
  }

  // ── 記錄表 ──
  const recs = c.records || [];
  if (recs.length) {
    const wrap = _el("div", "ncm-tablewrap");
    const t = _el("table", "ncm-kv ncm-records");
    // NCMODES ver 3 的 record 有 `maxF`（每次播放上限）＋ver 2 的 `steps`（一輪幾多步）。
    const hasMaxF = recs.some((r) => r.maxF !== undefined);
    const hasSteps = recs.some((r) => r.steps !== undefined);
    const cols = ["#", "type", "key", "名"];
    if (hasMaxF) cols.push("maxF");
    if (hasSteps) cols.push("步數");
    cols.push("unit", "值", "len");
    const thead = _el("tr");
    for (const col of cols) {
      thead.appendChild(_el("th", "", col));
    }
    t.appendChild(thead);
    for (const r of recs) {
      const tr = _el("tr");
      tr.appendChild(_el("td", "", r.n));
      tr.appendChild(_el("td", "", r.type_name));
      tr.appendChild(_el("td", "mono", r.key));
      tr.appendChild(_el("td", "mono", r.name || r.id_dec || "—"));
      if (hasMaxF) tr.appendChild(_el("td", "mono", r.maxF ?? "—"));
      if (hasSteps) tr.appendChild(_el("td", "mono", r.steps ?? "—"));
      tr.appendChild(_el("td", "", r.unit || "—"));
      const vtd = _el("td", "mono", r.value_text);
      if (r.value_note) vtd.title = r.value_note;
      tr.appendChild(vtd);
      tr.appendChild(_el("td", "", r.len));
      t.appendChild(tr);
    }
    wrap.appendChild(t);
    box.appendChild(wrap);
  } else if (c.kind === "nclayout") {
    box.appendChild(_el("p", "ncm-desc",
      "layout 係大 binary 表（aprog／job／runs），只解 header；payload 唔逐筆解。"));
  } else if (!errs.length) {
    box.appendChild(_el("p", "ncm-desc", "呢個檔有 0 筆記錄。"));
  }
}
