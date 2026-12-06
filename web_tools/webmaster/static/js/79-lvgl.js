/* ESP WebMaster — LVGL Studio（SPA view）
 *
 * 為什麼唔再係一條獨立頁／iframe？
 * ─────────────────────────────────────────────────────────────
 * 舊做法係 static/lvgl/index.html ＋ iframe：自己一套 header、自己一套色、
 * 自己一套 .btn，切入去似另一個網站；而且同外殼完全唔共享連線狀態。
 * 呢度改成同 IDE／模式／波形同一級嘅 view：
 *   · 顏色／間距用返 --bench-* token（index.html 的 <style>）；
 *   · 按鈕／chip／select 用返 .btn／.chip／.sel；
 *   · 連線狀態直接用外殼的 `state.connected`／`state.sim`（唔再自行 poll /api/info）；
 *   · 真機 HW_CTL 送出會寫入外殼終端（logLine），同時 server 的 activity 會入「活動」分頁；
 *   · rail 的「LVGL」＝同一個 SPA view（#lvgl），唔會再開第二份文件。
 *
 * 左邊＝設計模擬器（直接模擬目前項目／分頁的 HTML 設計，旋鈕／確認／返回可操作）；右邊＝設計目標
 * （JSON／元件樹／設計版本）、底部「模擬 UI 操作」同「真機硬件操作」分開。
 *
 * 載入次序：index.html 最後一批 <script>；78-lvfont.js 一定要先過呢個檔
 * （window.LVFontLib）。全部傳統 script、零 build step。
 */
"use strict";

window.LvglStudio = (function () {
  const W = 320, H = 240, SCALE = 2;      // 設計邏輯尺寸；模擬器最大放大 2×
  const $ = (s) => document.querySelector(s);
  const $$ = (s) => Array.from(document.querySelectorAll(s));

  // view 私有狀態（唔好同 00-core 的全域 state 撞名）
  const LV = {
    booted: false,
    booting: null,
    // JSON 模式用（ui_design 現況；唔再係左邊模擬器）
    design: null,
    pages: new Map(),
    pageId: null,
    themeMode: "light",
    dirty: false,
    syncing: false,
    tab: "json",
    cm: null,
    mode: (() => {
      const m = localStorage.getItem("espwm_lvgl_mode");
      return m === "json" ? "json" : m === "edit" ? "edit" : "preview";
    })(),
    // 設計項目（一個項目＝一整個設計；不同風格＝不同項目）
    targets: [],
    target: null,
    targetPageId: null,
    targetDirty: false,
    cmHtml: null,
    autosaveTimer: null,
    // 左邊「設計模擬器」
    simFocus: 0,
    simCands: [],
    simEdit: null,   // 調整中：{ kind, el }（選區塊 → 確認入調整 → 旋鈕改值）
    simScale: 1,
    simWidth: 0,
  };

  // ── 小工具 ───────────────────────────────────────────────
  function errToast(what, e) { toast(`${what}：${e && e.message ? e.message : e}`, "err", 7000); }
  function fmtTime(ts) {
    if (!ts) return "—";
    return new Date(ts * 1000).toLocaleString("zh-Hant", { hour12: false });
  }
  function pageDoc() { return LV.pages.get(LV.pageId)?.doc; }

  // ── 左邊：設計模擬器（HTML 設計稿，唔再係 canvas／ui_design 渲染）────────
  // 為什麼：而家「項目」＝一個完整 HTML 設計；模擬器要同項目／分頁一齊切，
  // 先喺工具內模擬到「主控畫面＋分頁分支＋旋鈕操作」，之後（下一步）才翻譯去
  // C／LVGL。呢個工具唔負責 firmware 整合。
  //
  // 設計稿約定（模擬器會自動偵測）：
  //   data-page="<pageId>"  → 確認／點擊＝跳去該分頁
  //   data-action="home"    → 確認／點擊＝返主控畫面
  //   data-nav              → 可聚焦，但確認唔跳頁（交俾稿內 JS）
  //   其他 button／a／[role=button] 都會自動加入聚焦清單。
  // focus 環用 inset box-shadow：畫喺元素內部，唔會被滾動容器（overflow）剪走。
  const SIM_FOCUS_CSS = `.sim-focus{outline:none !important;` +
    `box-shadow:inset 0 0 0 3px #2fe0a8, inset 0 0 14px rgb(47 224 168 / .18) !important;` +
    `border-radius:8px !important;}` +
    `.sim-editing{outline:none !important;` +
    `box-shadow:inset 0 0 0 3px #f5a83c, inset 0 0 16px rgb(245 168 60 / .22) !important;}`;

  function simFrame() { return $("#lvglSimFrame"); }
  function simDoc() {
    const f = simFrame();
    try { return f && f.contentDocument; } catch (_) { return null; }
  }
  function simPage() { return (LV.target?.pages || []).find((p) => p.id === LV.targetPageId); }
  function simHomeId() { return (LV.target?.pages || []).find((p) => p.role === "home")?.id || null; }

  function renderSim() {
    const f = simFrame();
    if (!f) return;
    const p = simPage();
    LV.simFocus = 0;
    LV.simCands = [];
    // srcdoc（唔加 sandbox）＝ same-origin，模擬器才可注入 focus 環／讀 DOM
    f.srcdoc = p ? p.html : "";
    updateSimFooter();
  }
  function injectSimCss(doc) {
    try {
      const st = doc.createElement("style");
      st.textContent = SIM_FOCUS_CSS;
      doc.head.appendChild(st);
    } catch (_) { /* ignore */ }
  }
  function simCandidates(doc) {
    if (!doc) return [];
    const nodes = doc.querySelectorAll(
      "[data-page],[data-action],[data-nav],button,a,[role=button]");
    return Array.from(nodes).filter((el) => {
      const r = el.getBoundingClientRect();
      return r.width > 0 && r.height > 0;
    });
  }
  function paintSimFocus() {
    const doc = simDoc();
    if (!doc) return;
    LV.simCands.forEach((el, i) => {
      const focused = i === LV.simFocus;
      el.classList.toggle("sim-focus", focused);
      el.classList.toggle("sim-editing", focused && !!(LV.simEdit && LV.simEdit.el === el));
    });
    const el = LV.simCands[LV.simFocus];
    if (el && el.scrollIntoView) {
      try { el.scrollIntoView({ block: "nearest", inline: "nearest" }); } catch (_) { /* */ }
    }
    updateSimFooter();
  }
  function refreshSimCands() {
    const doc = simDoc();
    if (!doc) return;
    LV.simCands = simCandidates(doc);
    if (LV.simFocus >= LV.simCands.length) LV.simFocus = Math.max(0, LV.simCands.length - 1);
    paintSimFocus();
  }
  function onSimLoad() {
    // 操作只有四個（旋鈕 ◀／▶、確認、返回）：模擬畫面唔接受滑鼠點擊，
    // 設計稿只考慮 encoder 導覽（同舊項目一致）。
    injectSimCss(simDoc());
    refreshSimCands();
  }
  function simActivate(el) {
    if (!el) return;
    const page = el.getAttribute("data-page");
    const action = el.getAttribute("data-action");
    if (page) { simGoto(page); return; }
    if (action === "home") { const h = simHomeId(); if (h) simGoto(h); return; }
    try { el.click(); } catch (_) { /* */ }
  }
  function simMove(d) {
    if (LV.simEdit) { simAdjust(d); return; }   // 調整中：旋鈕改值，唔係搬焦點
    if (!LV.simCands.length) { toast("呢一頁冇可操作項目", "warn"); return; }
    LV.simFocus = (LV.simFocus + d + LV.simCands.length) % LV.simCands.length;
    paintSimFocus();
  }
  function callSimHook(name, ...args) {
    const doc = simDoc();
    const fn = doc && doc.defaultView && doc.defaultView[name];
    if (typeof fn !== "function") return;
    try { fn(...args); } catch (e) { errToast("模擬操作失敗", e); }
  }
  function simEnterEdit(el) {
    LV.simEdit = { kind: el.getAttribute("data-edit") || "value", el };
    callSimHook("simEnter", LV.simEdit.kind);
    paintSimFocus();
    toast(`調整${LV.simEdit.kind === "brightness" ? "亮度" : "模式"}：旋鈕改值 · 確認完成`, "ok", 4000);
  }
  function simExitEdit() {
    LV.simEdit = null;
    paintSimFocus();
  }
  function simAdjust(d) {
    callSimHook("simAdjust", LV.simEdit.kind, d);
    paintSimFocus();       // 更新焦點環（頁面內容可能變咗）
  }
  function simConfirm() {
    if (LV.simEdit) {
      callSimHook("simCommit", LV.simEdit.kind);   // 確認才真正切換
      simExitEdit();
      return;
    }
    const el = LV.simCands[LV.simFocus];
    if (el && el.getAttribute("data-edit")) { simEnterEdit(el); return; }
    simActivate(el);
  }
  function simBack() {
    if (LV.simEdit) { simExitEdit(); return; }   // 先離開調整
    const home = simHomeId();
    if (!home) return;
    if (LV.targetPageId === home) { toast("已經喺主控畫面", "ok"); return; }
    simGoto(home);
  }
  async function simGoto(id) {
    if (!LV.target || !id || id === LV.targetPageId) return;
    await selectTargetPage(id);       // 同右邊同步：頁面 select／預覽／editor 一齊跟
  }
  function updateSimFooter() {
    const p = simPage();
    const meta = $("#lvglPageMeta");
    if (meta) meta.textContent = p ? `${p.title || p.id} · ${W}×${H}` : "—";
    const fi = $("#lvglFocusInfo");
    if (fi) {
      const el = LV.simCands[LV.simFocus];
      const label = el
        ? (el.getAttribute("data-page") ? `→ ${el.getAttribute("data-page")}`
          : el.getAttribute("data-edit") ? (el.getAttribute("data-edit") === "brightness" ? "亮度" : "模式")
          : el.getAttribute("data-action") ? `⚑ ${el.getAttribute("data-action")}`
          : ((el.querySelector(".nm,.mname,.t,.name")?.textContent || el.textContent || el.tagName || "").trim().slice(0, 16)))
        : "—";
      fi.textContent = LV.simEdit
        ? `調整中：${LV.simEdit.kind === "brightness" ? "亮度" : LV.simEdit.kind === "mode" ? "模式" : LV.simEdit.kind}（旋鈕改值 · 確認完成）`
        : LV.simCands.length
          ? `焦點 ${LV.simFocus + 1}/${LV.simCands.length}：${label}`
          : "焦點 —（此頁冇可操作項目）";
    }
    const hi = $("#lvglHistoryInfo");
    if (hi) {
      const isHome = !!(p && p.role === "home");
      hi.textContent = isHome ? "主控畫面" : "分頁";
      hi.className = "chip" + (isHome ? " led" : " amber");
    }
  }
  function renderSimPageSel() {
    const sel = $("#lvglPageSel");
    if (!sel) return;
    const pages = LV.target?.pages || [];
    sel.replaceChildren(...pages.map((p) => {
      const o = document.createElement("option");
      o.value = p.id;
      o.textContent = (p.role === "home" ? "★ " : "") + (p.title || p.id);
      return o;
    }));
    if (LV.targetPageId) sel.value = LV.targetPageId;
  }
  // 左右兩個畫面用同一個 scale（各自要放得入自己嘅格），確保大小／高度一致
  function fitScreens() {
    const stage = $("#lvglStage"), fitS = $("#lvglSimFit"), devS = $("#lvglSimDevice");
    const pane = $("#lvglPreviewPane"), fitP = $("#lvglPreviewFit"), devP = $("#lvglPreviewDevice");
    if (!stage || !fitS || !devS) return;
    const chrome = 18;       // device padding 8×2 + border 2
    const padS = 20;         // stage padding 10×2
    const padP = 16;         // preview pane padding 8×2
    if (!stage.clientWidth) return;
    let k = Math.min((stage.clientWidth - padS - chrome) / W,
                     (stage.clientHeight - padS - chrome) / H, SCALE);
    if (pane && pane.clientWidth && !pane.classList.contains("hidden")) {
      k = Math.min(k,
        (pane.clientWidth - padP - chrome) / W,
        (pane.clientHeight - padP - chrome) / H);
    }
    k = Math.max(0.5, k);
    LV.simScale = k;
    LV.simWidth = Math.round(W * k);
    const w = Math.max(1, Math.round((W + chrome) * k));
    const h = Math.max(1, Math.round((H + chrome) * k));
    fitS.style.width = `${w}px`;
    fitS.style.height = `${h}px`;
    devS.style.transform = `scale(${k.toFixed(4)})`;
    if (fitP && devP) {
      fitP.style.width = `${w}px`;
      fitP.style.height = `${h}px`;
      devP.style.transform = `scale(${k.toFixed(4)})`;
      // 兩邊 foot 高度唔同（右邊有掣）→ pane 高度差少少，畫面會一高一低；
      // 用 translateY 對齊兩個畫面的頂部。量之前先清走 translate，否則會來回震。
      fitP.style.transform = "";
      const dy = fitS.getBoundingClientRect().top - fitP.getBoundingClientRect().top;
      if (Math.abs(dy) >= 1) fitP.style.transform = `translateY(${Math.round(dy)}px)`;
    } else if (fitP) {
      fitP.style.transform = "";
    }
  }


  // ── 右側：元件樹／JSON ─────────────────────────────────────
  function renderTree(doc) {
    const root = $("#lvglTree");
    if (!root) return;
    const frag = document.createDocumentFragment();
    const walkDoc = (n, depth) => {
      if (!n || typeof n !== "object") return;
      const row = document.createElement("div");
      row.className = "trow";
      row.style.paddingLeft = `${depth * 10}px`;
      const ty = document.createElement("span");
      ty.className = "ttype"; ty.textContent = n.type || "?";
      const id = document.createElement("span");
      id.className = "tid"; id.textContent = n.id || "";
      const pos = document.createElement("span");
      pos.className = "tpos";
      pos.textContent = `x${n.x ?? 0} y${n.y ?? 0} · ${n.w ?? "auto"}×${n.h ?? "auto"}`;
      const val = document.createElement("span");
      val.className = "tval";
      val.textContent = String(n.text || n.glyph || n.items || n.source || n.bind?.text || "").slice(0, 40);
      row.append(ty, id, pos, val);
      frag.append(row);
      for (const c of n.children || []) walkDoc(c, depth + 1);
    };
    walkDoc(doc?.root, 0);
    root.replaceChildren(frag);
  }

  function jsonText() {
    return LV.cm ? LV.cm.getValue() : ($("#lvglJson")?.value ?? "");
  }
  function setJsonText(t) {
    LV.syncing = true;
    try {
      if (LV.cm) LV.cm.setValue(t);
      else if ($("#lvglJson")) $("#lvglJson").value = t;
    } finally {
      LV.syncing = false;
    }
  }
  function syncEditor() {
    const doc = pageDoc();
    if (!doc) return;
    setJsonText(JSON.stringify(doc, null, 2));
    renderTree(doc);
    LV.dirty = false;
    updateDirty();
  }
  function updateDirty() {
    const b = $("#lvglDirty");
    if (!b) return;
    // JSON 模式睇 JSON 工作副本；預覽／編輯都係 HTML 設計項目的 dirty
    const dirty = LV.mode === "json" ? LV.dirty : LV.targetDirty;
    b.textContent = dirty ? "未儲存" : "已同步";
    b.className = "chip" + (dirty ? " amber" : "");
  }
  function refreshPageSelect() {
    const sel = $("#lvglJsonPageSel");
    if (!sel || !LV.design) return;
    const opts = LV.design.pages.map((p) => {
      const o = document.createElement("option");
      o.value = p.id;
      const order = p.meta?.order ?? "";
      o.textContent = `${order} ${p.meta?.title || p.id}`.trim();
      return o;
    });
    sel.replaceChildren(...opts);
    sel.value = LV.pageId;
  }

  // ── CodeMirror（有就用；冇就 fallback <textarea>）───────────
  function ensureEditor() {
    if (LV.cm || !window.CodeMirror) return;
    const ta = $("#lvglJson");
    if (!ta) return;
    LV.cm = window.CodeMirror.fromTextArea(ta, {
      mode: "javascript",
      lineNumbers: true,
      tabSize: 2,
      indentUnit: 2,
      autoCloseBrackets: true,
      lineWrapping: false,
      viewportMargin: 30,
    });
    LV.cm.on("change", () => {
      if (LV.syncing) return;
      LV.dirty = true;
      updateDirty();
    });
  }

  // ── 設計版本（快照寫 ui_design/variants/）──────────────────
  function currentDesignSnapshot() {
    return {
      themeMode: LV.themeMode,
      start: LV.design.start,
      pages: LV.design.pages.map((p) => ({ path: p.path, doc: p.doc })),
    };
  }
  async function loadDesigns() {
    const box = $("#lvglDesigns");
    if (!box) return;
    try {
      const j = await api("/api/lvgl/designs");
      if (!j.designs?.length) {
        const p = document.createElement("p");
        p.className = "hint";
        p.textContent = "尚未儲存任何設計版本";
        box.replaceChildren(p);
        return;
      }
      const frag = document.createDocumentFragment();
      for (const d of j.designs) {
        const row = document.createElement("div");
        row.className = "lvgl-design-item";
        const name = document.createElement("span");
        name.className = "name"; name.textContent = d.name;
        const meta = document.createElement("span");
        meta.className = "meta";
        meta.textContent = `${d.pages} pages · ${fmtTime(d.saved_at)}`;
        const grow = document.createElement("span");
        grow.className = "grow";
        const load = document.createElement("button");
        load.className = "btn sm"; load.textContent = "載入";
        load.onclick = () => loadSavedDesign(d.file);
        const del = document.createElement("button");
        del.className = "btn sm ghost"; del.textContent = "刪除";
        del.onclick = () => deleteSavedDesign(d.file);
        row.append(name, meta, grow, load, del);
        frag.append(row);
      }
      box.replaceChildren(frag);
    } catch (e) {
      const p = document.createElement("p");
      p.className = "hint";
      p.textContent = `讀取設計清單失敗：${e.message}`;
      box.replaceChildren(p);
    }
  }
  async function saveDesign() {
    const name = ($("#lvglDesignName")?.value || "").trim();
    if (!name) { toast("先輸入設計名（例：launcher-v2）", "warn"); return; }
    try {
      const j = await api("/api/lvgl/designs", {
        method: "POST",
        headers: { "Content-Type": "application/json" },
        body: JSON.stringify({ name, design: currentDesignSnapshot() }),
      });
      toast(`已儲存：${j.path}`, "ok", 5000);
      logLine(`LVGL Studio：已儲存設計版本 ${name}`, "info");
      loadDesigns();
    } catch (e) { errToast("儲存失敗", e); }
  }
  async function loadSavedDesign(file) {
    try {
      const j = await api(`/api/lvgl/designs/${encodeURIComponent(file)}`);
      const design = j.design?.design;
      if (!design) throw new Error("檔案冇 design");
      for (const saved of design.pages || []) {
        const p = LV.design.pages.find((x) => x.path === saved.path);
        if (p) p.doc = saved.doc;
      }
      LV.pages = new Map(LV.design.pages.map((p) => [p.id, p]));
      LV.themeMode = design.themeMode || "light";
      LV.pageId = LV.design.start || LV.design.pages[0]?.id;
      refreshPageSelect();
      syncEditor();
      toast(`已載入設計：${j.design?.name || file}`, "ok");
    } catch (e) { errToast("載入失敗", e); }
  }
  async function deleteSavedDesign(file) {
    if (!confirm(`刪除設計版本 ${file}？`)) return;
    try {
      await api(`/api/lvgl/designs/${encodeURIComponent(file)}`, { method: "DELETE" });
      toast("已刪除", "ok");
      loadDesigns();
    } catch (e) { errToast("刪除失敗", e); }
  }
  function exportDesign() {
    const blob = new Blob([JSON.stringify(currentDesignSnapshot(), null, 2)],
                          { type: "application/json" });
    const a = document.createElement("a");
    a.href = URL.createObjectURL(blob);
    a.download = `lvgl-design-${Date.now()}.json`;
    a.click();
    setTimeout(() => URL.revokeObjectURL(a.href), 3000);
  }

  // ── 右邊模式：HTML 設計目標（預設）⇄ JSON 設計 ─────────────
  // 為什麼要 HTML 版：用 HTML／CSS 表達「想要的畫面」比直接寫 LVGL JSON 快好多；
  // 用家先喺呢度寫稿／討論，傾好之後 agent 再照稿轉 ui_design JSON。
  // 一個「設計項目」＝一整個設計；項目入面自己一組分頁（tabs）。
  const PAGE_STARTER_HTML = `<!doctype html>
<html lang="zh-Hant">
<head>
<meta charset="utf-8">
<title>分頁</title>
<style>
  html, body { margin: 0; width: 320px; height: 240px; overflow: hidden; }
  body { font-family: "PingFang TC", "Noto Sans TC", system-ui, sans-serif;
         background: #f2f5fa; color: #1f2937; }
  .screen { width: 320px; height: 240px; box-sizing: border-box;
            padding: 14px; display: flex; flex-direction: column; gap: 10px; }
  h1 { margin: 0; font-size: 18px; }
  .card { background: #fff; border: 1px solid #d7dee8; border-radius: 10px;
          padding: 10px 12px; font-size: 13px; }
</style>
</head>
<body>
  <div class="screen">
    <h1>新分頁</h1>
    <div class="card">用 HTML／CSS 畫呢一頁（320×240）。</div>
  </div>
</body>
</html>
`;

  function setRightMode(mode, { quiet = false } = {}) {
    LV.mode = mode === "json" ? "json" : mode === "edit" ? "edit" : "preview";
    localStorage.setItem("espwm_lvgl_mode", LV.mode);
    const isJson = LV.mode === "json";
    const isEdit = LV.mode === "edit";
    const htmlEl = $("#lvglHtmlMode"), jsonEl = $("#lvglJsonMode");
    if (htmlEl) htmlEl.classList.toggle("hidden", isJson);
    if (jsonEl) jsonEl.classList.toggle("hidden", !isJson);
    const modeChip = $("#lvglDesignModeChip");
    if (modeChip) {
      modeChip.textContent = isJson ? "JSON" : isEdit ? "編輯" : "預覽";
      modeChip.className = "chip" + (isJson ? "" : " led");
    }
    const dirChip = $("#lvglUiDir");
    const isPreview = LV.mode === "preview";
    const pageSel = $("#lvglPreviewPageSel");
    const pvFoot = $("#lvglPreviewFoot");
    if (dirChip) {
      dirChip.textContent = isJson ? "ui_design/" : "ui_design/targets/";
      dirChip.classList.toggle("hidden", isPreview);   // 預覽模式讓位俾分頁 dropdown
    }
    if (pageSel) pageSel.classList.toggle("hidden", !isPreview);
    if (pvFoot) pvFoot.classList.toggle("hidden", !isPreview);
    const editBtn = $("#lvglEditToggle"), jsonBtn = $("#lvglJsonToggle");
    if (editBtn) {
      editBtn.textContent = isEdit ? "◱ 預覽" : "✎ 編輯";
      editBtn.setAttribute("aria-pressed", String(isEdit));
    }
    if (jsonBtn) jsonBtn.setAttribute("aria-pressed", String(isJson));
    if (isJson) {
      const pv = $("#lvglPreviewPane");
      if (pv) pv.classList.add("hidden");
      ensureEditor();
      setTab(LV.tab);
      if (LV.cm) setTimeout(() => LV.cm.refresh(), 0);
    } else {
      ensureHtmlEditor();
      ensureTargets();
      const pvPane = $("#lvglPreviewPane"), edPane = $("#lvglEditPane");
      if (pvPane) pvPane.classList.toggle("hidden", LV.mode !== "preview");
      if (edPane) edPane.classList.toggle("hidden", LV.mode !== "edit");
      if (LV.mode === "preview") {
        renderPreview();
        requestAnimationFrame(fitScreens);
      }
      if (LV.mode === "edit" && LV.cmHtml) setTimeout(() => LV.cmHtml.refresh(), 0);
      updateTargetUI();
    }
    updateDirty();
  }

  // ── 設計項目（多個項目；每個項目自己一組分頁）─────────────
  function getTargetHtml() {
    return LV.cmHtml ? LV.cmHtml.getValue() : ($("#lvglHtml")?.value ?? "");
  }
  function setTargetHtml(html) {
    LV.syncing = true;
    try {
      if (LV.cmHtml) LV.cmHtml.setValue(html);
      else if ($("#lvglHtml")) $("#lvglHtml").value = html;
    } finally {
      LV.syncing = false;
    }
  }
  function ensureHtmlEditor() {
    if (LV.cmHtml || !window.CodeMirror) return;
    const ta = $("#lvglHtml");
    if (!ta) return;
    LV.cmHtml = window.CodeMirror.fromTextArea(ta, {
      mode: "xml",
      lineNumbers: true,
      tabSize: 2,
      indentUnit: 2,
      autoCloseBrackets: true,
      lineWrapping: false,
      viewportMargin: 30,
    });
    LV.cmHtml.on("change", () => {
      if (LV.syncing) return;
      markTargetDirty();
      schedulePreview();
    });
  }
  function updateTargetHint(text) {
    const previewEl = $("#lvglHtmlHint");
    const editEl = $("#lvglEditHint");
    const saved = text && String(text).startsWith("已") ? String(text) : "";
    if (previewEl) {
      previewEl.textContent = saved
        ? `即時預覽 · ${saved}`
        : (LV.target ? "即時預覽 · 按左邊「✎ 編輯」改 HTML" : "未有設計項目");
    }
    if (editEl) {
      editEl.textContent = saved || (LV.target
        ? "改完自動儲存（Ctrl/Cmd+S 即刻存）"
        : "未有設計項目：按「＋ 項目」開始");
    }
  }
  function markTargetDirty() {
    if (!LV.target) return;
    LV.targetDirty = true;
    updateDirty();
    clearTimeout(LV.autosaveTimer);
    LV.autosaveTimer = setTimeout(() => saveTarget({ quiet: true }), 1200);
  }
  async function flushTarget() {
    if (LV.target && LV.targetDirty) await saveTarget({ quiet: true });
  }
  async function loadTargets() {
    const j = await api("/api/lvgl/targets");
    LV.targets = j.targets || [];
    renderTargetSelect();
  }
  function fillTargetOptions(sel) {
    if (!sel) return;
    const opts = LV.targets.map((t) => {
      const o = document.createElement("option");
      o.value = t.slug;
      o.textContent = `${t.name}（${t.pages} 分頁）`;
      return o;
    });
    sel.replaceChildren(...opts);
    if (LV.target) sel.value = LV.target.slug;
  }
  function renderTargetSelect() {
    fillTargetOptions($("#lvglTargetSel"));   // 編輯模式 toolbar（項目下拉）
    renderProjSel();                          // 頂部「設計項目（風格）」下拉
  }
  // 頂部：設計項目下拉（一個風格／完整設計＝一個項目）；切換時模擬器＋設計目標一起跟
  function renderProjSel() {
    const sel = $("#lvglProjSel");
    if (!sel) return;
    const opts = LV.targets.map((t) => {
      const o = document.createElement("option");
      o.value = t.slug;
      o.textContent = `${t.name}（${t.pages} 頁）`;
      return o;
    });
    sel.replaceChildren(...opts);
    if (LV.target) sel.value = LV.target.slug;
    sel.disabled = !LV.targets.length;
  }
  function renderPreviewPageSel() {
    const sel = $("#lvglPreviewPageSel");
    if (!sel) return;
    const pages = LV.target?.pages || [];
    sel.replaceChildren(...pages.map((p) => {
      const o = document.createElement("option");
      o.value = p.id;
      o.textContent = (p.role === "home" ? "★ " : "") + (p.title || p.id);
      o.title = p.role === "home" ? "主控畫面（開機預設進入）" : "分頁";
      return o;
    }));
    if (LV.targetPageId) sel.value = LV.targetPageId;
  }
  function renderTargetTabs() {
    const box = $("#lvglTargetTabs");
    if (!box) return;
    const t = LV.target;
    if (!t) { box.replaceChildren(); return; }
    const frag = document.createDocumentFragment();
    for (const p of t.pages || []) {
      const b = document.createElement("button");
      b.type = "button";
      b.className = "tab";
      b.dataset.pageId = p.id;
      b.setAttribute("role", "tab");
      b.setAttribute("aria-selected", p.id === LV.targetPageId ? "true" : "false");
      b.textContent = (p.role === "home" ? "★ " : "") + (p.title || p.id);
      b.title = p.role === "home" ? `${p.id}（主控畫面 / 開機進入）` : p.id;
      frag.append(b);
    }
    box.replaceChildren(frag);
  }
  function loadTargetPage() {
    const p = (LV.target?.pages || []).find((x) => x.id === LV.targetPageId);
    setTargetHtml(p ? p.html : "");
    renderTargetTabs();
    renderPreviewPageSel();
    renderSimPageSel();
    updateTargetHint();
    updateHomeButtons();
    schedulePreview();
    renderSim();               // 左邊模擬器＋右邊預覽同一個項目／分頁
    updateDirty();
  }
  async function selectTarget(slug, { quiet = false } = {}) {
    if (!slug) return;
    await flushTarget();
    try {
      const j = await api(`/api/lvgl/targets/${encodeURIComponent(slug)}`);
      LV.target = j.target;
      // 開項目 → 入「主控畫面」；角色可以係項目入面任何一頁
      LV.targetPageId = j.target.home || (j.target.pages[0] || {}).id || null;
      LV.targetDirty = false;
      renderTargetSelect();
      loadTargetPage();
      updateTargetUI();
      if (!quiet) updateTargetHint(`已載入：${j.target.name}`);
    } catch (e) { errToast("設計項目載入失敗", e); }
  }
  async function selectTargetPage(id) {
    if (!LV.target || !id || id === LV.targetPageId) return;
    await flushTarget();
    LV.targetPageId = id;          // 只切換睇邊頁；主控畫面唔變
    loadTargetPage();
  }
  async function ensureTargets() {
    try {
      if (!LV.targets.length) await loadTargets();
      if (!LV.targets.length) {
        // 第一次入 HTML 模式：自動開一個項目，唔好交白卷
        const j = await api("/api/lvgl/targets", {
          method: "POST",
          headers: { "Content-Type": "application/json" },
          body: JSON.stringify({ name: "設計目標" }),
        });
        await loadTargets();
        await selectTarget(j.target.slug, { quiet: true });
        updateTargetHint("已建立預設設計項目；可以改 HTML 或者按「＋ 項目」開多個");
      } else if (!LV.target) {
        await selectTarget(LV.targets[0].slug, { quiet: true });
      } else {
        updateTargetUI();
      }
    } catch (e) { errToast("設計項目載入失敗", e); }
  }
  function currentHomeId() {
    return (LV.target?.pages || []).find((p) => p.role === "home")?.id || null;
  }
  function updateHomeButtons() {
    const isHome = !!LV.target && LV.targetPageId === currentHomeId();
    [$("#lvglPreviewSetHome"), $("#lvglTargetSetHome")].forEach((b) => {
      if (!b) return;
      b.textContent = isHome ? "★ 主控畫面" : "★ 設為主控";
      b.classList.toggle("amber", isHome);
      b.disabled = !LV.target || isHome;
      b.title = isHome
        ? "目前分頁就係主控畫面（開機預設進入這一頁）"
        : "把目前分頁設為主控畫面（開機預設進入）";
    });
  }
  async function setHomePage() {
    if (!LV.target) return;
    const pages = LV.target.pages || [];
    const cur = pages.find((p) => p.id === LV.targetPageId);
    if (!cur) return;
    if (cur.role === "home") { toast("呢一頁已經係主控畫面", "ok"); return; }
    pages.forEach((p) => { p.role = p.id === LV.targetPageId ? "home" : "page"; });
    updateTargetUI();
    await saveTarget({ quiet: true });
    updateTargetUI();
    updateSimFooter();
    toast(`「${cur.title || cur.id}」已設為主控畫面（開機進入）`, "ok", 6000);
    logLine(`LVGL Studio：主控畫面 → ${cur.id}`, "info");
  }
  function updateTargetUI() {
    renderTargetSelect();
    renderTargetTabs();
    renderSimPageSel();
    const del = $("#lvglTargetDelete");
    if (del) del.disabled = !LV.target;
    updateHomeButtons();
    updateTargetHint();
    const pvPane = $("#lvglPreviewPane"), edPane = $("#lvglEditPane");
    const pvFoot = $("#lvglPreviewFoot");
    if (pvPane) pvPane.classList.toggle("hidden", LV.mode !== "preview");
    if (edPane) edPane.classList.toggle("hidden", LV.mode !== "edit");
    if (pvFoot) pvFoot.classList.toggle("hidden", LV.mode !== "preview");
    if (LV.mode === "preview") { renderPreview(); fitScreens(); }
    updateDirty();
  }
  async function createTarget() {
    const name = window.prompt("新設計項目名稱（一整個設計；入面再分頁）", "設計目標");
    if (name === null) return;
    await flushTarget();
    try {
      const j = await api("/api/lvgl/targets", {
        method: "POST",
        headers: { "Content-Type": "application/json" },
        body: JSON.stringify({ name: name.trim() || "設計目標" }),
      });
      await loadTargets();
      await selectTarget(j.target.slug, { quiet: true });
      updateTargetHint(`已建立項目：${j.target.name}`);
      toast(`已建立設計項目「${j.target.name}」`, "ok");
    } catch (e) { errToast("建立設計項目失敗", e); }
  }
  async function deleteTarget() {
    if (!LV.target) return;
    if (!confirm(`刪除設計項目「${LV.target.name}」？整個項目（連分頁）都會刪除。`)) return;
    try {
      await api(`/api/lvgl/targets/${encodeURIComponent(LV.target.slug)}`, { method: "DELETE" });
      LV.target = null;
      LV.targetPageId = null;
      LV.targetDirty = false;
      await loadTargets();
      if (LV.targets.length) await selectTarget(LV.targets[0].slug, { quiet: true });
      else await ensureTargets();
      updateDirty();
      toast("已刪除設計項目", "ok");
    } catch (e) { errToast("刪除失敗", e); }
  }
  async function reloadTarget() {
    if (!LV.target) return;
    if (LV.targetDirty && !confirm("有未儲存改動，重新載入會失去，繼續？")) return;
    await selectTarget(LV.target.slug, { quiet: true });
    updateTargetHint("已由 ui_design/targets/ 重新載入");
  }
  async function reloadTargets() {
    await flushTarget();
    try {
      await loadTargets();
      if (LV.target && !LV.targets.some((t) => t.slug === LV.target.slug)) {
        LV.target = null;
      }
      if (!LV.target) {
        if (LV.targets.length) await selectTarget(LV.targets[0].slug, { quiet: true });
        else await ensureTargets();
      } else {
        updateTargetUI();
      }
      updateTargetHint("已重新讀取設計項目清單");
    } catch (e) { errToast("讀取設計項目失敗", e); }
  }
  async function addTargetPage() {
    if (!LV.target) return;
    await flushTarget();
    let n = (LV.target.pages || []).length + 1;
    let id = `page-${n}`;
    while (LV.target.pages.some((p) => p.id === id)) { n++; id = `page-${n}`; }
    LV.target.pages.push({ id, title: `分頁 ${n}`, role: "page", html: PAGE_STARTER_HTML });
    LV.targetPageId = id;
    loadTargetPage();
    markTargetDirty();
  }
  async function deleteTargetPage() {
    if (!LV.target) return;
    const pages = LV.target.pages || [];
    if (pages.length <= 1) { toast("最少要留一個分頁", "warn"); return; }
    const cur = pages.find((p) => p.id === LV.targetPageId);
    if (!confirm(`刪除分頁「${cur?.title || LV.targetPageId}」？`)) return;
    await flushTarget();
    const wasHome = pages.find((p) => p.id === LV.targetPageId)?.role === "home";
    LV.target.pages = pages.filter((p) => p.id !== LV.targetPageId);
    // 刪除嘅係主控畫面 → 第一頁接手（保證永遠有一個主控）
    if (wasHome || !LV.target.pages.some((p) => p.role === "home")) {
      LV.target.pages.forEach((p, i) => { p.role = i === 0 ? "home" : "page"; });
    }
    LV.targetPageId = LV.target.pages[0].id;
    loadTargetPage();
    markTargetDirty();
  }
  async function saveTarget({ quiet = false } = {}) {
    const t = LV.target;
    if (!t) return;
    clearTimeout(LV.autosaveTimer);
    const html = getTargetHtml();
    const cur = (t.pages || []).find((p) => p.id === LV.targetPageId);
    if (cur) cur.html = html;
    try {
      const j = await api(`/api/lvgl/targets/${encodeURIComponent(t.slug)}`, {
        method: "PUT",
        headers: { "Content-Type": "application/json" },
        body: JSON.stringify({
          name: t.name,
          home: (t.pages || []).find((p) => p.role === "home")?.id || null,
          pages: (t.pages || []).map((p) => ({
            id: p.id, title: p.title, role: p.role || "page", html: p.html,
          })),
        }),
      });
      const keepPage = LV.targetPageId;
      LV.target = j.target;
      LV.targetPageId = (j.target.pages || []).some((p) => p.id === keepPage)
        ? keepPage : (j.target.home || LV.targetPageId);
      LV.targetDirty = false;
      updateDirty();
      renderTargetTabs();
      renderPreviewPageSel();
      updateHomeButtons();
      const stamp = new Date().toLocaleTimeString("zh-Hant", { hour12: false });
      updateTargetHint(quiet ? `已自動儲存 ${stamp}` : `已儲存 ${stamp}`);
      if (!quiet) toast("設計項目已儲存", "ok");
    } catch (e) { errToast("儲存設計項目失敗", e); }
  }

  // ── 即時預覽（固定坐喺「設計目標」位置）──────────────────
  // 為咩用 data URL 而唔用 srcdoc：iframe 藏起（JSON／編輯模式）再顯示之後，
  // 再設同一個 srcdoc 值，Chrome 有時唔會重新載入 → 白畫面。data URL 每次都
  // 真的 navigate，切模式返嚟一定畫到。
  function renderPreview() {
    const frame = $("#lvglPreviewFrame");
    if (!frame) return;
    const html = LV.target ? getTargetHtml() : "";
    frame.removeAttribute("srcdoc");
    frame.src = "data:text/html;charset=utf-8," + encodeURIComponent(html);
  }
  let previewTimer = null;
  function schedulePreview() {
    clearTimeout(previewTimer);
    previewTimer = setTimeout(renderPreview, 260);
  }
  // 預覽畫面同左邊模擬器一樣：按 pane 可用空間等比放大（1:1 為上限 2×），上下置中

  // ── JSON 設計（舊工作副本）：套用到模擬 ─────────────────────
  function applyJson() {
    try {
      const doc = JSON.parse(jsonText());
      const p = LV.design.pages.find((x) => x.id === LV.pageId);
      if (!p) throw new Error("目前頁面唔喺設計內");
      p.doc = doc;
      p.meta = doc.meta || {};
      LV.pages.set(LV.pageId, p);
      LV.dirty = false;
      updateDirty();
      refreshPageSelect();
      renderTree(doc);
      toast("已套用到 JSON", "ok");
    } catch (e) { errToast("JSON 錯", e); }
  }

  // ── 真機操作（同模擬完全分開）─────────────────────────────
  function syncConnection() {
    // 直接讀外殼的共享狀態（10-connection.js 的 setConnected 會叫呢個）
    const real = !!state.connected && !state.sim;
    $$("[data-lvhw]").forEach((b) => { b.disabled = !real; });
    const badge = $("#lvglHwBadge"), hint = $("#lvglHwHint");
    if (!badge || !hint) return;
    if (!state.connected) {
      badge.textContent = "未連線";
      badge.className = "chip";
      hint.textContent = "未連線：先喺上面揀 port 連線（模擬器唔受影響）";
    } else if (state.sim) {
      badge.textContent = "模擬裝置";
      badge.className = "chip amber";
      hint.textContent = "而家係模擬裝置：真機操作要連實板";
    } else {
      badge.textContent = state.port || "實板";
      badge.className = "chip led";
      hint.textContent = "經 0x1401 HW_CTL 直送實板；同左邊模擬分開";
    }
  }
  async function hwSend(type, id, label, value) {
    if (!state.connected || state.sim) {
      toast("真機未連線（模擬裝置唔會送 HW_CTL）", "err");
      return;
    }
    try {
      await api("/api/lvgl/hw", {
        method: "POST",
        headers: { "Content-Type": "application/json" },
        body: JSON.stringify({ type, id, label, value }),
      });
    } catch (e) {
      toast(`真機操作失敗：${e.message}`, "err");
      logLine(`LVGL HW_CTL 失敗：${e.message}`, "err");
    }
  }
  async function hwRotate(d) {
    await hwSend(0xFE, 0, "enc_delta", d < 0 ? 0xFFFF : 1);
    logLine(`LVGL 真機：旋鈕 ${d < 0 ? "◀ −1" : "▶ +1"}（0x1401 enc_delta）`, "info");
  }
  async function hwVbtn(id) {
    if (!state.connected || state.sim) {
      toast("真機未連線（模擬裝置唔會送 HW_CTL）", "err");
      return;
    }
    await hwSend(8, id, "vbtn", 0);
    setTimeout(() => hwSend(8, id, "vbtn", 1), 90);
    logLine(`LVGL 真機：${id === 1 ? "確認" : "返回"}（0x1401 VBTN${id}）`, "info");
  }

  // ── tab 切換 ───────────────────────────────────────────────
  function setTab(name) {
    LV.tab = name;
    $$("#lvglJsonMode .lvgl-tabs .tab[data-lvtab]").forEach((b) =>
      b.setAttribute("aria-selected", b.dataset.lvtab === name ? "true" : "false"));
    $$("#lvglJsonMode .lvgl-pane").forEach((p) =>
      p.classList.toggle("hidden", p.dataset.lvpane !== name));
    if (name === "json") {
      ensureEditor();
      if (LV.cm) setTimeout(() => LV.cm.refresh(), 0);
    }
    if (name === "designs") loadDesigns();
  }

  // ── 事件綁定（只做一次）────────────────────────────────────
  function bindUI() {
    ensureEditor();

    // 模擬操作（旋鈕／確認／返回）→ 設計模擬器
    $$("[data-lvsim]").forEach((b) => b.addEventListener("click", () => {
      const op = b.dataset.lvsim;
      if (op === "rot-") simMove(-1);
      else if (op === "rot+") simMove(1);
      else if (op === "confirm") simConfirm();
      else if (op === "back") simBack();
    }));

    // sim iframe：每次載入注入 focus 環／click 處理
    const simF = $("#lvglSimFrame");
    if (simF) simF.addEventListener("load", onSimLoad);

    // 真機操作
    $$("[data-lvhw]").forEach((b) => b.addEventListener("click", () => {
      const op = b.dataset.lvhw;
      if (op === "rot-") hwRotate(-1);
      else if (op === "rot+") hwRotate(1);
      else if (op === "confirm") hwVbtn(1);
      else if (op === "back") hwVbtn(0);
    }));

    // 左邊「模擬分頁」／右邊「設計分頁」＝同一個選擇（項目頁），兩邊同步
    $("#lvglPageSel").addEventListener("change", (e) => simGoto(e.target.value));
    $("#lvglReload").addEventListener("click", () => reloadTargets());

    // JSON 設計 tab（只掃 JSON 模式入面；HTML 項目的分頁 tab 係另一組）
    $$("#lvglJsonMode .lvgl-tabs .tab[data-lvtab]").forEach((t) =>
      t.addEventListener("click", () => setTab(t.dataset.lvtab)));

    // JSON 工作副本（ui_design 現況；左邊模擬器唔再顯示佢）
    $("#lvglJsonPageSel").addEventListener("change", (e) => {
      LV.pageId = e.target.value;
      syncEditor();
    });
    $("#lvglApply").addEventListener("click", applyJson);
    $("#lvglFormat").addEventListener("click", () => {
      try { setJsonText(JSON.stringify(JSON.parse(jsonText()), null, 2)); }
      catch (e) { errToast("JSON 錯", e); }
    });
    $("#lvglRevert").addEventListener("click", syncEditor);
    $("#lvglJson").addEventListener("input", () => {
      if (LV.syncing || LV.cm) return;   // 有 CodeMirror 時由 change 事件處理
      LV.dirty = true;
      updateDirty();
    });

    // 設計版本
    $("#lvglSaveDesign").addEventListener("click", saveDesign);
    $("#lvglExport").addEventListener("click", exportDesign);

    // ── 右邊位置切換：HTML 預覽（預設）⇄ HTML 編輯 ⇄ JSON 設計 ──
    $("#lvglEditToggle").addEventListener("click", () =>
      setRightMode(LV.mode === "edit" ? "preview" : "edit"));
    $("#lvglJsonToggle").addEventListener("click", () =>
      setRightMode(LV.mode === "json" ? "preview" : "json"));

    // ── 設計項目（風格）下拉：切換時模擬器＋設計目標一起跟 ──
    $("#lvglProjSel").addEventListener("change", (e) => selectTarget(e.target.value));
    $("#lvglProjAdd").addEventListener("click", createTarget);

    // ── HTML 設計目標：項目內分頁（右邊 select，同左邊同步）──
    $("#lvglTargetSel").addEventListener("change", (e) => selectTarget(e.target.value));
    $("#lvglPreviewPageSel").addEventListener("change", (e) => simGoto(e.target.value));
    $("#lvglPreviewSetHome").addEventListener("click", setHomePage);
    $("#lvglTargetSetHome").addEventListener("click", setHomePage);
    $("#lvglTargetNew").addEventListener("click", createTarget);
    $("#lvglTargetReload").addEventListener("click", () => reloadTargets());
    $("#lvglTargetDelete").addEventListener("click", deleteTarget);
    $("#lvglTargetAddPage").addEventListener("click", addTargetPage);
    $("#lvglTargetDelPage").addEventListener("click", deleteTargetPage);
    $("#lvglTargetTabs").addEventListener("click", (e) => {
      const b = e.target.closest("button[data-page-id]");
      if (b) selectTargetPage(b.dataset.pageId);
    });
    $("#lvglHtmlSave").addEventListener("click", () => saveTarget());
    $("#lvglHtmlRevert").addEventListener("click", reloadTarget);
    $("#lvglHtml").addEventListener("input", () => {
      if (LV.syncing || LV.cmHtml) return;   // 有 CodeMirror 時由 change 事件處理
      markTargetDirty();
      schedulePreview();
    });

    // 鍵盤：只喺呢個 view 生效；輸入框／編輯器內唔搶
    document.addEventListener("keydown", (e) => {
      if (state.view !== "lvgl") return;
      if ((e.ctrlKey || e.metaKey) && !e.altKey && String(e.key).toLowerCase() === "s") {
        e.preventDefault();      // 唔好俾 browser「儲存頁面」
        if (LV.mode === "json") applyJson();
        else saveTarget();
        return;
      }
      if (e.ctrlKey || e.metaKey || e.altKey) return;
      const t = e.target;
      if (t && (t.closest?.("input, textarea, select, .CodeMirror") || t.isContentEditable)) return;
      if (e.key === "ArrowLeft" || e.key === "ArrowUp") { e.preventDefault(); simMove(-1); }
      else if (e.key === "ArrowRight" || e.key === "ArrowDown") { e.preventDefault(); simMove(1); }
      else if (e.key === "Enter" || e.key === " ") { e.preventDefault(); simConfirm(); }
      else if (e.key === "Escape" || e.key === "Backspace") { e.preventDefault(); simBack(); }
    });

    window.addEventListener("resize", () => {
      if (state.view !== "lvgl") return;
      fitScreens();
    });

    // 離開頁面前提醒未儲存的 HTML 目標改動（外殼嘅 handler 只理 IDE／檔案）
    window.addEventListener("beforeunload", (e) => {
      if (!LV.targetDirty) return;
      e.preventDefault();
      e.returnValue = "";
    });
  }

  // ── 載入／重載設計（JSON 模式用的 ui_design）──────────────
  async function reloadDesign({ quiet = false } = {}) {
    const j = await api("/api/lvgl/design");
    if (!j.ok) throw new Error("design API 失敗");
    LV.design = j;
    LV.pages = new Map(j.pages.map((p) => [p.id, p]));
    LV.pageId = j.start || j.pages[0]?.id;
    LV.themeMode = "light";
    refreshPageSelect();
    syncEditor();
    if (!quiet) {
      toast(`已重新載入 ${j.pages.length} 頁（${j.ui_dir || "ui_design"}）`, "ok", 5000);
      logLine(`LVGL Studio：重新載入設計（${j.pages.length} 頁）`, "info");
    }
  }

  // ── 生命週期 ───────────────────────────────────────────────
  async function boot() {
    if (LV.booted) return;
    if (LV.booting) return LV.booting;
    LV.booting = (async () => {
      bindUI();
      // JSON 模式用的 ui_design（左邊模擬器已經改為 HTML 設計，唔再畫 canvas）
      await reloadDesign({ quiet: true });
      await ensureTargets();
      setRightMode(LV.mode, { quiet: true });
      fitScreens();
      syncConnection();
      LV.booted = true;
    })().catch((e) => {
      toast(`LVGL Studio 載入失敗：${e.message}`, "err", 9000);
    }).finally(() => { LV.booting = null; });
    return LV.booting;
  }

  async function onShow() {
    await boot();
    // 入 view 時 layout 先有尺寸：再 fit 一次 + CodeMirror refresh
    fitScreens();
    await ensureTargets();
    renderSim();
    requestAnimationFrame(() => {
      fitScreens();
    });
    if (LV.mode === "json") {
      if (LV.cm) setTimeout(() => LV.cm.refresh(), 0);
    } else if (LV.mode === "edit") {
      if (LV.cmHtml) setTimeout(() => LV.cmHtml.refresh(), 0);
    }
    syncConnection();
    updateDirty();
  }

  // 載入完成後如果 view 已經係 lvgl（deep link 經 switchView 會自己叫 onShow，
  // 呢個 fallback 針對 script 次序／重載）
  return { onShow, syncConnection, reload: reloadDesign };
})();
