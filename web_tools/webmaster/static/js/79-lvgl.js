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
 * 保留 Studio 原本的概念：左邊真機 .bin 字型 canvas 模擬、右邊設計目標
 * （JSON／元件樹／設計版本）、底部「模擬 UI 操作」同「真機硬件操作」分開。
 *
 * 載入次序：index.html 最後一批 <script>；78-lvfont.js 一定要先過呢個檔
 * （window.LVFontLib）。全部傳統 script、零 build step。
 */
"use strict";

window.LvglStudio = (function () {
  // 版本印記：頁面貼 link 去錯頁／renderer 行為同 docs 唔一致時，先用
  // console 睇 `window.__lvglStudioRev` 對唔對得上（瀏覽器 cache 舊 js 會扮新）。
  window.__lvglStudioRev = "2026-12-09h";
  const W = 320, H = 240, SCALE = 2;      // 模擬器邏輯尺寸；canvas backing = 2×
  const $ = (s) => document.querySelector(s);
  const $$ = (s) => Array.from(document.querySelectorAll(s));

  // view 私有狀態（唔好同 00-core 的全域 state 撞名）
  const LV = {
    booted: false,
    booting: null,
    design: null,
    pages: new Map(),
    pageId: null,
    history: [],
    focus: 0,
    edit: false,
    themeMode: "light",
    nav: [],
    focusRect: null,
    brightness: 100,
    wifi: true,
    osd: false,
    uptime: 0,
    heapHist: new Array(32).fill(96),
    dirty: false,
    syncing: false,          // setValue 期間唔好標 dirty
    rowOverrides: new Map(), // `${page}:${listId}` → scroll offset
    scrollY: new Map(),      // `${page}:${objId}` → scroll 容器內容 offset（px）
    switches: new Map(),
    sliders: new Map(),
    tab: "json",
    cm: null,                // JSON CodeMirror（冇 CodeMirror 就 fallback textarea）
    timer: null,
    // ── 右邊位置模式：preview（HTML 預覽，預設）／edit（HTML 編輯）／json（JSON 設計）──
    // 舊值 "html"（上一個版本）一律當 preview。
    mode: (() => {
      const m = localStorage.getItem("espwm_lvgl_mode");
      return m === "json" ? "json" : m === "edit" ? "edit" : "preview";
    })(),
    targets: [],             // 設計項目清單 [{slug,name,pages,start,updated_at,fw}]
    target: null,            // 目前項目 {slug,name,start,pages:[{id,title,html}],fw}
    targetPageId: null,
    targetDirty: false,
    // 左邊固定係真 LVGL（wasm）。JS canvas 只保留喺 DOM 做內部 layout／元件樹
    // 計算，唔再顯示、亦冇切換掣（右邊 HTML 設計本身已經係 JS 版對照）。
    wasmFocus: null,         // 真 LVGL 回報的焦點 {index,count,id}
    // ── 項目自己的 LVGL 復現：一個項目＝一套 HTML 設計 ＋ 一套復現 ──
    // pages: Map<頁面id, {id,title,meta,doc}>；bind: {HTML分頁id: 復現頁id}
    fw: { start: null, bind: {}, pages: new Map(), summary: null },
    cmHtml: null,            // HTML CodeMirror
    autosaveTimer: null,
  };
  const F = { zh: null, zh_s: null, icon: null };   // 真機 .bin 字型（zh 16／zh_s 12／icon）
  let canvas = null;
  let ctx = null;

  // ── 小工具 ───────────────────────────────────────────────
  function errToast(what, e) { toast(`${what}：${e && e.message ? e.message : e}`, "err", 7000); }

  function fmtTime(ts) {
    if (!ts) return "—";
    return new Date(ts * 1000).toLocaleString("zh-Hant", { hour12: false });
  }

  function ensureCtx() {
    if (!canvas) {
      canvas = $("#lvglScreen");
      if (canvas) ctx = canvas.getContext("2d");
    }
    return !!ctx;
  }

  function font(role) {
    if (role === "icon") return F.icon;
    if (role === "zh_s") return F.zh_s || F.zh;      // 12 px 細字（zh_hant_12）
    if (role === "numS") return F.zh_s || F.zh;      // montserrat 12 ≈ zh_s
    return F.zh;                                     // zh／numM／numL／numXL
  }

  function color(v, def) {
    const th = LV.design?.themes?.[LV.themeMode] || LV.design?.themes?.light || {};
    const raw = v || def;
    if (!raw) return "#000";
    if (typeof raw === "string" && raw.startsWith("0x")) {
      return "#" + raw.slice(2).padStart(6, "0");
    }
    const hit = th.colors?.[raw] ?? th.colors?.[def];
    if (typeof hit === "string" && hit.startsWith("0x")) return "#" + hit.slice(2).padStart(6, "0");
    return hit || "#888";
  }
  function num(v, def) { return Number.isFinite(v) ? v : def; }
  function radius(v, def = 0) {
    if (Number.isFinite(v)) return v;
    const th = LV.design?.themes?.[LV.themeMode] || {};
    return Number(th.radii?.[v] ?? def);
  }
  function iconGlyph(name) {
    const v = LV.design?.icons?.[name];
    if (!v) return "";
    const n = typeof v === "string" ? parseInt(v, 0) : Number(v);
    return Number.isFinite(n) ? String.fromCodePoint(n) : "";
  }
  // 目前模擬頁：項目自帶嘅 LVGL 復現（fw/<id>.json）優先，冇先落返韌體內建設計
  function fwPage() { return LV.fw.pages.get(LV.pageId) || null; }
  function pageDoc() { return fwPage()?.doc || LV.pages.get(LV.pageId)?.doc; }
  function pageMeta() { return fwPage()?.meta || LV.pages.get(LV.pageId)?.meta || {}; }

  // ── 模擬值（同 firmware runtime 對應的 binding key）─────────
  function heapBytes() {
    const t = LV.uptime;
    return 98500 + Math.round(Math.sin(t / 9) * 900 + Math.sin(t / 3.1) * 240);
  }
  function stateValue(key) {
    switch (key) {
      case "sys.heap": return String(heapBytes());
      case "sys.uptime": return String(LV.uptime);
      case "sys.frame_ms": return "20";
      case "sys.fw": return "sim";
      case "sys.idf": return "v6.1.1";
      case "dev.id": return "0x9830";
      case "dev.mac": return "68:EE:8F:41:98:30";
      case "net.wifi.enable": return LV.wifi ? "1" : "0";
      case "net.wifi.ssid": return "NCSD-9830";
      case "net.hostname": return "ncp-9830";
      case "ui.page": return LV.pageId;
      case "disp.brightness": return String(LV.brightness);
      case "net.links": return String((LV.design?.items?.["nc4.links"] || []).length);
      case "pixel.available": case "now.available": case "pca.available":
      case "remote.available": return "0";
      default: return "—";
    }
  }
  function bindText(spec) {
    if (spec == null) return "";
    if (typeof spec === "string") {
      const k = spec.replace(/^state:/, "");
      return stateValue(k);
    }
    if (typeof spec === "object" && spec.fmt) {
      const args = (spec.args || []).map((a) => bindText(a));
      let i = 0;
      return String(spec.fmt).replace(/%s/g, () => args[i++] ?? "?");
    }
    return "?";
  }
  function labelText(n) {
    if (n.text != null) return n.text;
    if (n.bind?.text != null) return bindText(n.bind.text);
    return "";
  }
  function switchChecked(n) {
    const k = `${LV.pageId}:${n.id}`;
    if (LV.switches.has(k)) return LV.switches.get(k);
    if (n.bind?.checked != null) {
      const v = bindText(n.bind.checked);
      return v === "1" || v === "true";
    }
    return !!n.checked;
  }
  function sliderValue(n) {
    const k = `${LV.pageId}:${n.id}`;
    if (LV.sliders.has(k)) return LV.sliders.get(k);
    if (n.bind?.value != null) {
      const v = Number(bindText(n.bind.value));
      return Number.isFinite(v) ? v : 50;
    }
    return num(n.value, 0);
  }
  function chartSeries(n) {
    const raw = LV.heapHist.slice(-num(n.points, 32));
    return raw.map((v) => Math.max(0, Math.min(num(n.range_max, 120), v)));
  }

  // ── 版面：先把 JSON 樹算成絕對座標，再畫 ────────────────────
  // 注意：78-lvfont.js 的 measure() 回傳「寬度數字」（同 LVGL size_to_content 一致），
  // 唔係 {w,h} 物件；早期版本當佢係物件，令 label 寬度變 NaN（樹顯示 NaN×19）。
  function textWidth(f, text) {
    if (!f) return text.length * 8;
    const m = f.measure(text);
    return Number.isFinite(m) ? m : (m?.w ?? 0);
  }
  function measure(n) {
    const f = font(n.font || "zh");
    const text = labelText(n);
    return { w: n.w ?? textWidth(f, text), h: n.h ?? (f ? f.lineHeight : 18) };
  }
  function layoutNode(n, ox, oy, parent, out) {
    const box = {
      node: n, type: n.type, id: n.id, x: ox + num(n.x, 0), y: oy + num(n.y, 0),
      w: num(n.w, 0), h: num(n.h, 0), children: [], parent, rows: [],
    };
    switch (n.type) {
      case "screen":
        box.x = 0; box.y = 0; box.w = W; box.h = H;
        break;
      case "label": {
        const m = measure(n);
        box.w = m.w; box.h = m.h;
        break;
      }
      case "icon": {
        const f = F.icon;
        box.w = n.w ?? (f ? f.measure(iconGlyph(n.glyph)) : 16);
        box.h = n.h ?? (f ? f.lineHeight : 16);
        break;
      }
      case "button": box.w = num(n.w, 80); box.h = num(n.h, 32); break;
      case "switch": box.w = num(n.w, 44); box.h = num(n.h, 24); break;
      case "slider": box.w = num(n.w, 160); box.h = num(n.h, 16); break;
      case "bar": box.w = num(n.w, 160); box.h = num(n.h, 12); break;
      case "list": {
        const items = LV.design?.items?.[n.items] || [];
        const rowH = num(n.row_h, 24);
        box.w = num(n.w, 296);
        box.h = num(n.h, Math.max(1, items.length) * rowH);
        box.rowH = rowH;
        box.items = items;
        box.listId = n.id;
        break;
      }
      case "chart": box.w = num(n.w, 280); box.h = num(n.h, 100); break;
      default: break;
    }
    out.push(box);
    if (n.type === "list") {
      let y = 0;
      for (const it of box.items) {
        box.rows.push({ node: n, item: it, x: box.x, y: box.y + y, w: box.w, h: box.rowH - 2, rowH: box.rowH });
        y += box.rowH;
      }
    }
    // scroll 容器（n.scroll=true）：子座標係「內容座標」，畫嘅時候按 offset 捲動；
    // offset 由 buildNav 跟焦點調整（見下面），所以 focus 行永遠捲到睇得見。
    const scrollOff = n.scroll
      ? (LV.scrollY.get(`${LV.pageId}:${n.id}`) || 0) : 0;
    for (const c of n.children || []) {
      layoutNode(c, box.x, box.y - scrollOff, box, box.children);
    }
    return box;
  }
  function walk(box, fn) {
    fn(box);
    for (const c of box.children) walk(c, fn);
    for (const r of box.rows) fn(r);
  }
  function layoutPage(doc) {
    const out = [];
    const root = layoutNode(doc.root, 0, 0, null, out);
    return { root, all: out };
  }

  // ── 動作（同 ui_design 的 action 名對齊）────────────────────
  function normAction(a, itemId) {
    if (!a) return null;
    if (typeof a === "string") return { action: a, arg: null };
    const action = a.action || a.name;
    if (!action) return null;
    return { action, arg: a.arg ?? itemId ?? null };
  }
  // 模擬器頁 id 解析：項目復現（fw）優先；亦收 HTML 分頁 id（經 fw.bind）同
  // 韌體內建頁 id（項目未復現時後備）。回傳 fw 頁 id；唔識就 null。
  function resolveSimPage(id) {
    if (!id) return null;
    if (LV.fw.pages.has(id)) return id;
    const bound = fwIdOf(id);
    if (bound) return bound;
    if (LV.pages.has(id)) return id;
    return null;
  }
  // 左邊換頁之後，右邊 HTML 設計目標跟去同一頁（有綁定才切）。只做
  // setTargetPageId＋重畫，唔會再叫 applyProjectPage，避免互相觸發。
  function syncRightToSim(fwId) {
    if (!LV.target) return;
    const html = htmlIdOf(fwId);
    if (!html || html === LV.targetPageId) return;
    LV.targetPageId = html;
    loadTargetPage();
    setLvglHash();
  }
  function enterPage(id) {
    const fwId = resolveSimPage(id);
    if (!fwId) { toast(`頁面 ${id} 唔存在`, "err"); return; }
    showSimPage(fwId, { pushHistory: true, syncRight: true });
  }
  function goBack() {
    if (LV.edit) { LV.edit = false; render(); return; }
    if (!LV.history.length) return;
    const prev = LV.history.pop();
    showSimPage(prev, { syncRight: true, resetHistory: false });
  }
  function goHome() {
    const homeFw = fwIdOf(LV.target?.home) || LV.fw.start;
    if (homeFw && LV.fw.pages.has(homeFw)) {
      showSimPage(homeFw, { syncRight: true });
      return;
    }
    LV.history = [];
    LV.focus = 0;
    LV.pageId = LV.design.start || LV.design.pages[0]?.id;
    const sel = $("#lvglPageSel");
    if (sel) sel.value = LV.pageId;
    syncEditor();
    render();
  }
  function runAction(spec, itemId) {
    const a = normAction(spec, itemId);
    if (!a) return;
    switch (a.action) {
      case "page.enter": enterPage(a.arg); break;
      case "page.back": goBack(); break;
      case "page.home": goHome(); break;
      case "theme.toggle":
        LV.themeMode = LV.themeMode === "light" ? "dark" : "light";
        $("#lvglThemeSel").value = LV.themeMode;
        render();
        break;
      case "theme.set":
        if (a.arg === "dark" || a.arg === "light") {
          LV.themeMode = a.arg; $("#lvglThemeSel").value = a.arg; render();
        }
        break;
      case "brightness.set": {
        const v = Math.max(0, Math.min(100, Number(a.arg)));
        if (Number.isFinite(v)) {
          LV.brightness = v;
          for (const [k] of LV.sliders) if (k.endsWith(":bright_sl")) LV.sliders.delete(k);
          render();
        }
        break;
      }
      case "osd.toggle": LV.osd = !LV.osd; toast(`模擬 OSD ${LV.osd ? "ON" : "OFF"}`); break;
      case "wifi.toggle": LV.wifi = !LV.wifi; render(); break;
      default: toast(`模擬：${a.action}${a.arg ? " [" + a.arg + "]" : ""}`);
    }
  }
  function activateFocused() {
    const it = LV.nav[LV.focus];
    if (!it) return;
    if (it.kind === "slider") { LV.edit = !LV.edit; render(); return; }
    if (it.kind === "switch") {
      const k = `${LV.pageId}:${it.id}`;
      LV.switches.set(k, !switchChecked(it.node));
      const a = normAction(it.node.on_change, null);
      if (a) runAction(it.node.on_change, null);
      else render();
      return;
    }
    if (it.kind === "listrow") { runAction(it.node.on_press, it.item?.id); return; }
    if (it.action) runAction(it.action, null);
    else render();
  }
  function rotate(d) {
    if (d === 0) return;
    if (LV.edit) {
      const it = LV.nav[LV.focus];
      if (it?.kind === "slider") {
        const k = `${LV.pageId}:${it.id}`;
        const v = Math.max(0, Math.min(100, sliderValue(it.node) + d));
        LV.sliders.set(k, v);
        const a = normAction(it.node.on_change, null);
        if (a?.action === "brightness.set") {
          LV.brightness = v;
          for (const [kk] of LV.sliders) if (kk !== k && kk.endsWith(":bright_sl")) LV.sliders.delete(kk);
        }
        render();
        return;
      }
    }
    if (!LV.nav.length) return;
    LV.focus = (LV.focus + d + LV.nav.length) % LV.nav.length;
    render();
  }

  // ── 繪製 ───────────────────────────────────────────────────
  function rrect(x, y, w, h, r) {
    ctx.beginPath();
    const rr = Math.max(0, Math.min(r, Math.min(w, h) / 2));
    ctx.moveTo(x + rr, y);
    ctx.arcTo(x + w, y, x + w, y + h, rr);
    ctx.arcTo(x + w, y + h, x, y + h, rr);
    ctx.arcTo(x, y + h, x, y, rr);
    ctx.arcTo(x, y, x + w, y, rr);
    ctx.closePath();
  }
  function drawLabel(n, bx) {
    const f = font(n.font || "zh");
    const text = labelText(n);
    if (!f) return;
    ctx.fillStyle = color(n.color, "text");
    f.draw(ctx, text, bx.x, bx.y, ctx.fillStyle);
  }
  function drawIcon(n, bx) {
    const f = F.icon;
    const g = iconGlyph(n.glyph);
    if (!f || !g) return;
    ctx.fillStyle = color(n.color, "text2");
    f.draw(ctx, g, bx.x, bx.y, ctx.fillStyle);
  }
  function drawButton(n, bx) {
    const kind = n.kind || "primary";
    let bg, fg = "#fff";
    if (kind === "danger") { bg = color("danger_bg", "danger_bg"); fg = color("danger"); }
    else if (kind === "secondary") { bg = color("surface", "surface"); fg = color("text2"); }
    else { bg = color("primary", "primary"); }
    rrect(bx.x, bx.y, bx.w, bx.h, radius(n.radius, 8));
    ctx.fillStyle = bg; ctx.fill();
    if (kind === "secondary") { ctx.strokeStyle = color("border"); ctx.lineWidth = 1; ctx.stroke(); }
    const f = font(n.font || "zh");
    const text = n.text || labelText(n);
    if (f) {
      const tw = textWidth(f, text);
      ctx.fillStyle = fg;
      f.draw(ctx, text, bx.x + (bx.w - tw) / 2, bx.y + (bx.h - f.lineHeight) / 2, fg);
    }
  }
  function drawSwitch(n, bx) {
    const on = switchChecked(n);
    const r = bx.h / 2;
    rrect(bx.x, bx.y, bx.w, bx.h, r);
    ctx.fillStyle = on ? color(n.color, "primary") : color(n.track, "track");
    ctx.fill();
    const kr = r - 3;
    ctx.beginPath();
    ctx.arc(on ? bx.x + bx.w - r : bx.x + r, bx.y + r, Math.max(1, kr), 0, Math.PI * 2);
    ctx.fillStyle = color(n.knob, "surface");
    ctx.fill();
  }
  function drawSlider(n, bx) {
    const v = Math.max(0, Math.min(100, sliderValue(n))) / 100;
    const r = bx.h / 2;
    rrect(bx.x, bx.y, bx.w, bx.h, r);
    ctx.fillStyle = color(n.track, "track"); ctx.fill();
    rrect(bx.x, bx.y, Math.max(bx.h, bx.w * v), bx.h, r);
    ctx.fillStyle = color(n.color, "primary"); ctx.fill();
    const kr = 8;
    ctx.beginPath();
    ctx.arc(bx.x + Math.max(kr, Math.min(bx.w - kr, bx.w * v)), bx.y + bx.h / 2, kr, 0, Math.PI * 2);
    ctx.fillStyle = color(n.knob, "primary"); ctx.fill();
    ctx.strokeStyle = color("surface"); ctx.lineWidth = 2; ctx.stroke();
  }
  function drawList(n, bx) {
    const listId = bx.listId || n.id || "list";
    const off = LV.rowOverrides.get(`${LV.pageId}:${listId}`) || 0;
    const box = bx;
    ctx.save();
    rrect(box.x, box.y, box.w, box.h, radius(n.style?.radius, 0));
    ctx.clip();
    ctx.fillStyle = color(n.style?.bg, "bg");
    ctx.fillRect(box.x, box.y, box.w, box.h);
    for (let i = 0; i < box.rows.length; i++) {
      const row = box.rows[i];
      const y = row.y - off;
      if (y + row.h < box.y || y > box.y + box.h) continue;
      rrect(row.x, y, row.w, row.h, 4);
      ctx.fillStyle = color("surface", "surface"); ctx.fill();
      ctx.strokeStyle = color("border", "border"); ctx.lineWidth = 1; ctx.stroke();
      const ff = F.icon;
      if (ff && row.item.icon) {
        ff.draw(ctx, iconGlyph(row.item.icon) || "", row.x + 8, y + (row.h - ff.lineHeight) / 2, color("text2"));
      }
      const fz = F.zh;
      if (fz) fz.draw(ctx, row.item.title || row.item.id || "", row.x + 32,
                      y + (row.h - fz.lineHeight) / 2, color("text"));
      if (ff) ff.draw(ctx, iconGlyph("chevron-right"), row.x + row.w - 24,
                      y + (row.h - ff.lineHeight) / 2, color("text3"));
    }
    ctx.restore();
  }
  function drawChart(n, bx) {
    rrect(bx.x, bx.y, bx.w, bx.h, radius(n.style?.radius, 0));
    ctx.fillStyle = color("surface", "surface"); ctx.fill();
    ctx.strokeStyle = color("border", "border"); ctx.lineWidth = 1; ctx.stroke();
    ctx.save();
    rrect(bx.x + 1, bx.y + 1, bx.w - 2, bx.h - 2, radius(n.style?.radius, 0));
    ctx.clip();
    ctx.strokeStyle = color("border", "border");
    for (let i = 1; i < 4; i++) {
      const y = bx.y + (bx.h * i) / 4;
      const x = bx.x + (bx.w * i) / 4;
      ctx.beginPath(); ctx.moveTo(bx.x + 4, y); ctx.lineTo(bx.x + bx.w - 4, y); ctx.stroke();
      ctx.beginPath(); ctx.moveTo(x, bx.y + 4); ctx.lineTo(x, bx.y + bx.h - 4); ctx.stroke();
    }
    const vals = chartSeries(n);
    const max = Math.max(1, num(n.range_max, 120));
    ctx.beginPath();
    vals.forEach((v, i) => {
      const x = bx.x + 6 + ((bx.w - 12) * i) / Math.max(1, vals.length - 1);
      const y = bx.y + bx.h - 6 - ((bx.h - 12) * v) / max;
      i ? ctx.lineTo(x, y) : ctx.moveTo(x, y);
    });
    ctx.strokeStyle = color("primary", "primary");
    ctx.lineWidth = 2;
    ctx.stroke();
    ctx.restore();
  }
  function drawBox(bx) {
    const n = bx.node;
    switch (n.type) {
      case "screen":
        ctx.fillStyle = color(n.style?.bg, "bg");
        ctx.fillRect(0, 0, W, H);
        break;
      case "obj": {
        const st = n.style || {};
        rrect(bx.x, bx.y, bx.w, bx.h, radius(st.radius, 0));
        // 同真 LVGL 一樣支援「bg ＋ bg2 ＋ grad」同 bg opa：設計稿用半透明玻璃卡
        // 同兩層漸變做背景，canvas 唔可以只填死色（會蓋成一片實色）。
        const c1 = color(st.bg, "surface");
        const c2 = st.bg2 ? color(st.bg2, st.bg) : null;
        const opa = Number.isFinite(Number(st.opa)) && st.opa != null
          ? Math.max(0, Math.min(255, Number(st.opa))) / 255 : 1;
        ctx.save();
        ctx.globalAlpha = opa;
        if (c2 && (st.grad === "ver" || st.grad === "hor")) {
          const g = st.grad === "hor"
            ? ctx.createLinearGradient(bx.x, 0, bx.x + bx.w, 0)
            : ctx.createLinearGradient(0, bx.y, 0, bx.y + bx.h);
          g.addColorStop(0, c1);
          g.addColorStop(1, c2);
          ctx.fillStyle = g;
        } else {
          ctx.fillStyle = c1;
        }
        ctx.fill();
        ctx.restore();
        const bw = num(st.border, 0);
        if (bw > 0) {
          ctx.save();
          ctx.globalAlpha = num(st.border_opa, 255) / 255;
          ctx.strokeStyle = color(st.border_color, "border");
          ctx.lineWidth = bw;
          ctx.stroke();
          ctx.restore();
        }
        break;
      }
      case "label": drawLabel(n, bx); break;
      case "icon": drawIcon(n, bx); break;
      case "button": drawButton(n, bx); break;
      case "switch": drawSwitch(n, bx); break;
      case "slider": drawSlider(n, bx); break;
      case "bar": {
        rrect(bx.x, bx.y, bx.w, bx.h, bx.h / 2);
        ctx.fillStyle = color(n.track, "track"); ctx.fill();
        break;
      }
      case "list": drawList(n, bx); break;
      case "chart": drawChart(n, bx); break;
      default: break;
    }
    // scroll 容器：子內容 clip 喺容器內（圓角），捲出界都唔會畫出卡外
    if (n.scroll) {
      ctx.save();
      rrect(bx.x, bx.y, bx.w, bx.h, radius(n.style?.radius, 0));
      ctx.clip();
    }
    for (const c of bx.children) drawBox(c);
    if (n.scroll) ctx.restore();
  }
  function collectCandidates(layout) {
    const byId = new Map();
    const rows = [];
    walk(layout.root, (bx) => {
      if (bx.id && (bx.node.type === "button" || bx.node.type === "switch" ||
                    bx.node.type === "slider")) {
        byId.set(bx.id, {
          id: bx.id, kind: bx.node.type, node: bx.node,
          action: bx.node.on_press, rect: bx,
        });
      }
      if (bx.rows?.length) {
        for (const row of bx.rows) {
          rows.push({
            id: `${bx.listId || bx.node.id || "list"}:${row.item.id}`, kind: "listrow",
            node: row.node, item: row.item,
            action: row.node.on_press, rect: row, listId: bx.listId || bx.node.id,
          });
        }
      }
    });
    return { byId, rows, listBoxes: layout.all.filter((b) => b.type === "list") };
  }
  function buildNav(layout) {
    const { byId, rows, listBoxes } = collectCandidates(layout);
    const nav = [];
    // 同 firmware runtime 一樣：list rows 喺 build 時自動入 nav，之後才 append 頁面 nav 表
    for (const r of rows) nav.push(r);
    const specNav = pageDoc()?.nav || [];
    for (const spec of specNav) {
      const cand = byId.get(spec.id);
      if (cand) {
        nav.push(cand);
      } else {
        let found = null;
        walk(layout.root, (bx) => { if (bx.id === spec.id && !found) found = bx; });
        if (found) {
          nav.push({ id: spec.id, kind: spec.kind || spec.id, node: found.node,
                     action: found.node.on_press, rect: found });
        }
      }
    }
    LV.nav = nav;
    if (LV.focus >= nav.length) LV.focus = Math.max(0, nav.length - 1);
    // 焦點喺 list 外面時，計 scroll offset
    const it = nav[LV.focus];
    if (it?.kind === "listrow") {
      const lb = listBoxes.find((b) => (b.listId || b.node.id) === it.listId);
      if (lb && it.rect) {
        let off = LV.rowOverrides.get(`${LV.pageId}:${it.listId}`) || 0;
        const rel = it.rect.y - off - lb.y;
        if (rel < 0) off += rel;
        else if (rel + it.rect.h > lb.h) off += rel + it.rect.h - lb.h;
        const fixed = Math.max(0, off);
        LV.rowOverrides.set(`${LV.pageId}:${it.listId}`, fixed);
        // 令 focus 框／點擊都跟住捲動後嘅位置
        for (const nv of nav) {
          if (nv.kind === "listrow" && nv.listId === it.listId && nv.rect) {
            nv.rect = { ...nv.rect, y: nv.rect.y - fixed };
          }
        }
      }
    }
    // 通用 scroll 容器（obj + "scroll": true）：focus 行走出可視範圍就捲到睇得見。
    // 只改 offset；第二輪 layout 會用新 offset 重算，focus 框就自然跟住。
    if (it?.rect) {
      let p = it.rect.parent;
      while (p && !p.node?.scroll) p = p.parent;
      if (p) {
        const key = `${LV.pageId}:${p.id}`;
        const off = LV.scrollY.get(key) || 0;
        let contentBottom = p.y;
        for (const c of p.children) contentBottom = Math.max(contentBottom, c.y + c.h);
        const contentH = contentBottom - p.y + off;      // 唔隨 offset 變
        const maxOff = Math.max(0, contentH + 6 - p.h);  // 底部留 6px padding
        const pad = 6;
        const top = it.rect.y - p.y;
        let next = Math.min(off, maxOff);
        if (top < pad) next = off + top - pad;
        else if (top + it.rect.h > p.h - pad) next = off + top + it.rect.h - (p.h - pad);
        next = Math.max(0, Math.min(maxOff, next));
        if (next !== off) LV.scrollY.set(key, next);
      }
    }
    LV.focusRect = it?.rect || null;
  }
  function render() {
    if (!ensureCtx() || !LV.design || !LV.pageId) return;
    const doc = pageDoc();
    if (!doc) return;
    ctx.setTransform(SCALE, 0, 0, SCALE, 0, 0);
    ctx.clearRect(0, 0, W, H);
    const layout = layoutPage(doc);
    // scroll offset 要用上一版 focus 先知道；先 build 再畫再 build 一次（兩次都便宜）
    buildNav(layout);
    const doc2 = pageDoc();
    const layout2 = layoutPage(doc2);
    drawBox(layout2.root);
    buildNav(layout2);
    // 焦點框：頁面可以喺 doc 頂層用 focus_color 指定（renderdock 全部用品牌綠
    // 0x3DDC97，同真 LVGL harness 一致）；唔寫就落 theme primary。
    const fr = LV.focusRect;
    if (fr) {
      const focusCss = LV.edit
        ? color("warning", "warning")
        : color(pageDoc()?.focus_color, "primary");
      ctx.save();
      ctx.strokeStyle = focusCss;
      ctx.lineWidth = 2;
      rrect(fr.x - 2, fr.y - 2, fr.w + 4, fr.h + 4,
            Math.max(6, radius(fr.node?.style?.radius, 6)));
      ctx.stroke();
      ctx.restore();
    }
    // 頁面 meta／狀態（工作副本改 meta 之後 footer 要即刻跟）
    const m = pageDoc()?.meta || pageMeta();
    const metaEl = $("#lvglPageMeta");
    if (metaEl) metaEl.textContent = `${m.title || LV.pageId} · ${W}×${H}`;
    // 左 pane 只顯示真 LVGL，焦點由 wasm postMessage 上報（canvas 唔係畫緊嘢）。
    updateWasmFocusLine();
    const histEl = $("#lvglHistoryInfo");
    if (histEl) histEl.textContent = `history ${LV.history.length}｜theme ${LV.themeMode}`;
    renderTree(layout2);
  }

  // 真 LVGL 模式下，焦點由 wasm postMessage 上報（canvas 唔係畫緊嘢）。
  function updateWasmFocusLine() {
    const el = $("#lvglFocusInfo");
    if (!el) return;
    const wf = LV.wasmFocus;
    if (!wf) { el.textContent = "焦點 —（真 LVGL 載入中）"; return; }
    el.textContent = wf.count
      ? `焦點 ${wf.index + 1}/${wf.count}：${wf.id}（真 LVGL）`
      : "焦點：—（此頁喺真 LVGL 冇可聚焦元件）";
  }

  // ── 右側：元件樹／JSON ─────────────────────────────────────
  function renderTree(layout) {
    const root = $("#lvglTree");
    if (!root) return;
    const frag = document.createDocumentFragment();
    walk(layout.root, (bx) => {
      const n = bx.node;
      const row = document.createElement("div");
      row.className = "trow";
      const t = document.createElement("span");
      t.className = "ttype"; t.textContent = n.type;
      const id = document.createElement("span");
      id.className = "tid"; id.textContent = bx.id || "";
      const pos = document.createElement("span");
      pos.className = "tpos";
      pos.textContent = `x${Math.round(bx.x)} y${Math.round(bx.y)} · ${Math.round(bx.w)}×${Math.round(bx.h)}`;
      const val = document.createElement("span");
      val.className = "tval";
      val.textContent = String(n.text || n.glyph || n.items || n.source || "").slice(0, 40);
      row.append(t, id, pos, val);
      frag.append(row);
    });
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
    setJsonText(fmtJson(doc));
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
    const sel = $("#lvglPageSel");
    if (!sel) return;
    const pages = [...LV.fw.pages.values()];
    if (!pages.length) {
      const o = document.createElement("option");
      o.value = "";
      o.textContent = "（未有復現）";
      o.disabled = true;
      sel.replaceChildren(o);
      sel.value = "";
      return;
    }
    const opts = pages.map((p) => {
      const o = document.createElement("option");
      o.value = p.id;
      const html = htmlIdOf(p.id);
      o.textContent = (html ? "" : "◦ ") + (p.title || p.id);
      o.title = `fw/${p.id}.json` + (html ? ` ⇄ ${html}.html` : "（未掛任何 HTML 分頁）");
      return o;
    });
    // 明確「呢一頁未復現」→ 唔好自己跳去其他頁（會同右邊顯示唔一致）
    if (LV.simPageMissing) {
      const o = document.createElement("option");
      o.value = "";
      o.textContent = "（此頁未復現）";
      o.disabled = true;
      o.title = "呢一頁未有 fw/<分頁id>.json；按「＋ 復現」開一頁，或者揀其他已復現的頁";
      sel.replaceChildren(o, ...opts);
      sel.value = "";
      return;
    }
    sel.replaceChildren(...opts);
    if (!LV.fw.pages.has(LV.pageId)) LV.pageId = LV.fw.start || pages[0].id;
    sel.value = LV.pageId || "";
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
      $("#lvglThemeSel").value = LV.themeMode;
      LV.history = [];
      LV.focus = 0;
      LV.edit = false;
      LV.pageId = LV.design.start;
      LV.rowOverrides.clear();
      LV.switches.clear();
      LV.sliders.clear();
      refreshPageSelect();
      syncEditor();
      render();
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
    const projSel = $("#lvglPreviewProjectSel"), pageSel = $("#lvglPreviewPageSel");
    const pvFoot = $("#lvglPreviewFoot");
    if (dirChip) {
      dirChip.textContent = isJson ? "ui_design/" : "ui_design/targets/";
      dirChip.classList.toggle("hidden", isPreview);   // 預覽模式讓位俾項目／分頁 dropdown
    }
    if (projSel) projSel.classList.toggle("hidden", !isPreview);
    if (pageSel) pageSel.classList.toggle("hidden", !isPreview);
    if (pvFoot) pvFoot.classList.toggle("hidden", !isPreview);
    const editBtn = $("#lvglEditToggle"), jsonBtn = $("#lvglJsonToggle");
    if (editBtn) {
      editBtn.textContent = isEdit ? "預覽" : "編輯";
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
        requestAnimationFrame(fitPreview);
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
      o.textContent = t.name;
      o.title = `${t.name} · ${t.pages} 分頁${t.home ? " · ★ " + t.home : ""}`;
      return o;
    });
    sel.replaceChildren(...opts);
    if (LV.target) sel.value = LV.target.slug;
  }
  function renderTargetSelect() {
    fillTargetOptions($("#lvglTargetSel"));            // 編輯模式 toolbar
    fillTargetOptions($("#lvglPreviewProjectSel"));    // 預覽模式 header
    fillTargetOptions($("#lvglProjSel"));               // 頂部設計項目 bar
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
    updateTargetHint();
    updateHomeButtons();
    schedulePreview();
    updateDirty();
  }
  // ── HTML 分頁 ⇄ 項目復現頁 的綁定 ──────────────────────────
  // 一個項目＝一套 HTML 設計 ＋ 一套 LVGL 復現；兩邊預設用同一個頁面 id，
  // 唔同名就喺 project.json 的 fw.bind 寫明（例：control → control_panel）。
  function fwIdOf(htmlId) {
    if (!htmlId) return null;
    const v = (LV.fw.bind && LV.fw.bind[htmlId]) || htmlId;
    return LV.fw.pages.has(v) ? v : null;
  }
  function htmlIdOf(fwId) {
    if (!fwId) return null;
    for (const p of LV.target?.pages || []) {
      if (((LV.fw.bind && LV.fw.bind[p.id]) || p.id) === fwId) return p.id;
    }
    return null;
  }
  function fwChip() {
    const c = $("#lvglFwChip");
    if (!c) return;
    const n = LV.fw.pages.size;
    const s = LV.fw.summary;
    if (!n) {
      c.textContent = `復現 0/${(LV.target?.pages || []).length || 0}`;
      c.className = "chip amber";
      c.title = "呢個項目仲未有 LVGL 復現：按「＋ 復現」開一頁，或者由韌體內建匯入";
      return;
    }
    c.textContent = `復現 ${n} 頁` + (s ? ` · 覆蓋 ${s.bound}/${s.html}` : "");
    c.className = "chip led";
    c.title = `復現頁：${[...LV.fw.pages.keys()].join("、")}`;
  }

  // 空白復現頁：先用 simulator 兩個 renderer 都畫得出的類型（obj／label）
  // 字型用 zh（zh_hant_16，cmap 1213）；zh_s 只有 221 字，「復現／真／字／型」都冇。
  function fwStarterDoc(id, title) {
    return {
      version: 1,
      meta: { id, title: title || id, order: 0 },
      nav: [],
      root: {
        type: "screen",
        style: { bg: "0x07080C" },
        children: [
          {
            // wasm harness 係控制面板專用：用 0×0＋畫面外的 mode_card 收走殘留焦點框
            type: "obj", id: "mode_card", x: -60, y: -60, w: 0, h: 0,
            style: { bg: "0x07080C", opa: 0, border: 0 },
          },
          {
            type: "label", x: 14, y: 10, font: "zh", color: "0xE9EEF7",
            text: title || id,
          },
          {
            type: "label", x: 14, y: 34, font: "zh", color: "0x52607A",
            text: "LVGL 復現 · 真機字型",
          },
        ],
      },
    };
  }

  // 開一頁空復現（跟目前 HTML 分頁同名）→ 之後喺「JSON」度畫
  async function createFwPage() {
    if (!LV.target) { toast("先揀一個設計項目", "warn"); return; }
    const cur = (LV.target.pages || []).find((p) => p.id === LV.targetPageId);
    const id = LV.targetPageId || "page-1";
    if (LV.fw.pages.has(id)) {
      toast(`復現頁 ${id} 已經存在`, "warn");
      showSimPage(id);
      return;
    }
    const doc = fwStarterDoc(id, cur?.title || id);
    try {
      await api(`/api/lvgl/targets/${encodeURIComponent(LV.target.slug)}`
        + `/fw/${encodeURIComponent(id)}`, {
        method: "PUT",
        headers: { "Content-Type": "application/json" },
        body: JSON.stringify({ doc }),
      });
      await loadFw(LV.target.slug);
      refreshPageSelect();
      fwChip();
      showSimPage(id);
      updateTargetHint(`已開復現頁 fw/${id}.json（切去「JSON」分頁就係畫它）`);
      toast(`已開復現頁：${id}`, "ok");
    } catch (e) { errToast("開復現頁失敗", e); }
  }

  // 由韌體內建（ui_design/pages）或者另一個項目匯入復現頁
  async function importFw(from) {
    if (!LV.target) return;
    const src = from || "ui_design";
    try {
      const j = await api(`/api/lvgl/targets/${encodeURIComponent(LV.target.slug)}/fw/import`, {
        method: "POST",
        headers: { "Content-Type": "application/json" },
        body: JSON.stringify({ from: src }),
      });
      await loadFw(LV.target.slug);
      refreshPageSelect();
      fwChip();
      applyProjectPage();
      const label = src === "ui_design" ? "韌體內建" : src;
      updateTargetHint(`由${label}匯入 ${j.imported.length} 頁復現`
        + (j.skipped.length ? `（${j.skipped.length} 頁已存在，冇覆蓋）` : ""));
      toast(`已由${label}匯入 ${j.imported.length} 頁復現`, "ok", 6000);
    } catch (e) { errToast("匯入復現失敗", e); }
  }

  async function deleteFwPage() {
    const id = LV.pageId;
    if (!LV.target || !id || !LV.fw.pages.has(id)) { toast("目前冇復現頁", "warn"); return; }
    if (!confirm(`刪除復現頁 fw/${id}.json？（HTML 分頁唔會受影響）`)) return;
    try {
      await api(`/api/lvgl/targets/${encodeURIComponent(LV.target.slug)}`
        + `/fw/${encodeURIComponent(id)}`, { method: "DELETE" });
      await loadFw(LV.target.slug);
      refreshPageSelect();
      fwChip();
      applyProjectPage();
      toast(`已刪除復現頁 ${id}`, "ok");
    } catch (e) { errToast("刪除復現頁失敗", e); }
  }

  // 未復現空狀態的文案（項目完全冇 fw／只係呢一頁冇 fw 兩種講法）
  function showNoFw(msg) {
    const box = $("#lvglNoFw");
    if (box) {
      box.classList.remove("hidden");
      const t = box.querySelector(".nofw-title");
      const h = box.querySelector(".nofw-hint");
      if (msg?.title && t) t.textContent = msg.title;
      if (msg?.hint && h) h.textContent = msg.hint;
      if (!msg) {                        // 還原文案（項目完全冇復現）
        if (t) t.textContent = "呢個設計項目未有 LVGL 復現";
        if (h) {
          h.innerHTML = "設計原意：一個項目＝一套 HTML 設計 ＋ 一套對應的模擬器復現。<br>"
            + "呢個項目仲未有 <code>fw/</code>；可以自己開一頁，或者由韌體內建匯入。";
        }
      }
    }
    if (ctx && canvas) {
      ctx.fillStyle = "#0b0e13";
      ctx.fillRect(0, 0, canvas.width, canvas.height);
    }
  }

  // 左邊模擬器換去某一頁復現（JS canvas 同真 LVGL wasm 跟同一份 JSON）。
  // opts.pushHistory＝由模擬器內部導覽入頁（保留返回歷史）；預設換頁／換項目
  // 係 resetHistory。opts.syncRight＝右邊 HTML 設計目標跟去同一頁。
  function showSimPage(fwId, { pushHistory = false, syncRight = false, resetHistory = true } = {}) {
    const box = $("#lvglNoFw");
    if (!fwId || !LV.fw.pages.has(fwId)) {
      LV.pageId = null;
      LV.simPageMissing = true;
      const htmlId = LV.targetPageId;
      const htmlTitle = (LV.target?.pages || []).find((p) => p.id === htmlId)?.title
        || htmlId || "（未揀頁）";
      if (LV.fw.pages.size) {
        // 項目有復現，只是這一頁未有 → 唔可以偷偷畫第喲頁
        showNoFw({
          title: `「${htmlTitle}」呢一頁未有 LVGL 復現`,
          hint: `呢個項目已經有 ${LV.fw.pages.size} 頁復現（${[...LV.fw.pages.keys()].join("、")}），`
            + `但「${htmlId || "?"}」仲未有一份。按「＋ 復現」開一頁，`
            + `或者喺左邊下拉揀其他已經復現的頁。`,
        });
      } else {
        showNoFw(null);
      }
      setJsonText("");
      refreshPageSelect();
      const metaEl = $("#lvglPageMeta");
      if (metaEl) metaEl.textContent = `未有復現 · ${W}×${H}`;
      const focusEl = $("#lvglFocusInfo");
      if (focusEl) focusEl.textContent = "焦點 —";
      const histEl = $("#lvglHistoryInfo");
      if (histEl) histEl.textContent = `history 0｜theme ${LV.themeMode}`;
      const tree = $("#lvglTree");
      if (tree) {
        const p = document.createElement("p");
        p.className = "hint";
        p.style.padding = "8px";
        p.textContent = LV.fw.pages.size
          ? `「${htmlId || "?"}」未有復現頁（fw/${htmlId || "?"}.json）`
          : "呢個項目未有復現頁（fw/<分頁id>.json）";
        tree.replaceChildren(p);
      }
      fwChip();
      return;
    }
    if (box) box.classList.add("hidden");
    // 導覽歷史：入新頁時把「而家嗰頁」推入去；普通換頁就清空。
    const prev = LV.pageId;
    if (pushHistory) {
      if (prev && prev !== fwId) LV.history.push(prev);
    } else if (resetHistory) {
      LV.history = [];
    }
    LV.simPageMissing = false;
    LV.pageId = fwId;
    LV.scrollY = new Map();               // 換頁＝新 content，捲動位置重設
    LV.wasmFocus = null;                  // 新頁等 wasm 報焦點
    LV.focus = 0;
    LV.edit = false;
    refreshPageSelect();                  // 下拉永遠反映「呢個項目」的復現頁
    const sel = $("#lvglPageSel");
    if (sel) sel.value = fwId;
    // 左 pane 永遠係真 LVGL（wasm）；冇 JS canvas 切換。
    showWasm();
    try { syncEditor(); render(); } catch (e) { /* canvas 未 ready 時忽略 */ }
    fwLoadIntoSim(fwId);
    if (syncRight) syncRightToSim(fwId);
    setLvglHash();
    fwChip();
  }

  // 左 pane 只顯示真 LVGL（WebAssembly）。JS canvas 唔再係用家選項（以前係因為
  // wasm 只有控制面板 harness 先被迫用 canvas；2026-12-09 重寫 sim_main.c 後
  // 9 頁都有真 LVGL focus／scroll／四操作，JS 版由右邊 HTML 設計負責對照）。

  // 整個項目換過去：左邊跟目前 HTML 分頁綁定的復現頁
  // （呢一頁未復現就老實講，唔會借第喲頁；純 fw 項目冇任何 HTML 綁定才用 start）
  function projectHasAnyBind() {
    return (LV.target?.pages || []).some((p) => fwIdOf(p.id));
  }
  function applyProjectPage() {
    const direct = fwIdOf(LV.targetPageId);
    if (direct) { showSimPage(direct); return; }
    if (LV.fw.pages.size && !projectHasAnyBind()) {
      showSimPage(LV.fw.start || [...LV.fw.pages.keys()][0]);
      return;
    }
    showSimPage(null);
  }

  // ── 深層連結：`#lvgl?t=<項目>&p=<分頁>` ────────────────────
  // t 收 **slug（id）** 或者 **項目名（中文名都可以）**；p 收 HTML 分頁 id
  // （例 `#lvgl?t=renderdock-glass&p=control`、`#lvgl?t=A股 AMOLED 看板`）。
  // 咁「我們現在做邊個項目／邊頁」就寫在網址上：你貼條 link 過來，
  // 我 reload 之後開的一定係同一頁，唔需要靠估。
  const LVGL_TARGET_KEY = "espwm_lvgl_target";

  function lvglHash() {
    const hash = location.hash || "";
    if (!hash.startsWith("#lvgl")) return new URLSearchParams("");
    const i = hash.indexOf("?");
    return new URLSearchParams(i >= 0 ? hash.slice(i + 1) : "");
  }

  // 由 slug／名／部分名搵返 slug（大小寫不拘；唔中回 null）
  function resolveSlug(v) {
    const s = String(v == null ? "" : v).trim();
    if (!s) return null;
    const list = LV.targets || [];
    const lc = s.toLowerCase();
    const hit = list.find((t) => t.slug === s)
      || list.find((t) => t.name === s)
      || list.find((t) => String(t.slug).toLowerCase() === lc)
      || list.find((t) => String(t.name).toLowerCase() === lc)
      || list.find((t) => String(t.slug).toLowerCase().includes(lc)
        || String(t.name).toLowerCase().includes(lc));
    return hit ? hit.slug : null;
  }

  // 把目前項目／分頁寫返上網址（replaceState：唔會整多條歷史紀錄、
  // 亦唔會觸發 hashchange 令自己再跑一次）
  function setLvglHash() {
    if (state.view !== "lvgl" || !LV.target) return;
    const q = new URLSearchParams();
    q.set("t", LV.target.slug);
    if (LV.targetPageId) q.set("p", LV.targetPageId);
    const want = `#lvgl?${q.toString()}`;
    if (location.hash !== want) history.replaceState(null, "", want);
  }

  // 開 view／reload 之後：跟網址（唔得就上次個項目）揀返項目同分頁
  async function applyDeepLink() {
    const q = lvglHash();
    const want = resolveSlug(q.get("t"))
      || resolveSlug(localStorage.getItem(LVGL_TARGET_KEY));
    if (want && (!LV.target || LV.target.slug !== want)) {
      await selectTarget(want, { quiet: true });
    }
    const page = q.get("p");
    if (page && LV.target && LV.targetPageId !== page
        && (LV.target.pages || []).some((p) => p.id === page)) {
      await selectTargetPage(page);
    }
    setLvglHash();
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
      await loadFw(slug);
      renderTargetSelect();
      loadTargetPage();
      updateTargetUI();
      applyProjectPage();
      try { localStorage.setItem(LVGL_TARGET_KEY, LV.target.slug); } catch (e) { /* 私隱模式 */ }
      setLvglHash();
      if (!quiet) updateTargetHint(`已載入：${j.target.name}`);
    } catch (e) { errToast("設計項目載入失敗", e); }
  }
  async function selectTargetPage(id) {
    if (!LV.target || !id || id === LV.targetPageId) return;
    await flushTarget();
    LV.targetPageId = id;          // 只切換睇邊頁；主控畫面唔變
    loadTargetPage();
    applyProjectPage();            // 左邊模擬器跟住換去呢頁綁定的復現
    setLvglHash();                 // 網址記住「邊頁」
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
        // 先跟網址，再跟上次個項目，最後才落預設
        const pref = resolveSlug(lvglHash().get("t"))
          || resolveSlug(localStorage.getItem(LVGL_TARGET_KEY))
          || "renderdock-glass";
        const hit = LV.targets.find((t) => t.slug === pref)
          || LV.targets.find((t) => t.slug === "renderdock-glass")
          || LV.targets[0];
        await selectTarget(hit.slug, { quiet: true });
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
    toast(`「${cur.title || cur.id}」已設為主控畫面（開機進入）`, "ok", 6000);
    logLine(`LVGL Studio：主控畫面 → ${cur.id}`, "info");
  }
  function updateTargetUI() {
    renderTargetSelect();
    renderTargetTabs();
    const del = $("#lvglTargetDelete");
    if (del) del.disabled = !LV.target;
    updateHomeButtons();
    updateTargetHint();
    const pvPane = $("#lvglPreviewPane"), edPane = $("#lvglEditPane");
    const pvFoot = $("#lvglPreviewFoot");
    if (pvPane) pvPane.classList.toggle("hidden", LV.mode !== "preview");
    if (edPane) edPane.classList.toggle("hidden", LV.mode !== "edit");
    if (pvFoot) pvFoot.classList.toggle("hidden", LV.mode !== "preview");
    if (LV.mode === "preview") { renderPreview(); fitPreview(); }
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
        await selectTarget(LV.target.slug, { quiet: true });   // 連復現一齊重讀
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
  function fitPreview() {
    const pane = $("#lvglPreviewPane");
    const fit = $("#lvglPreviewFit"), dev = $("#lvglPreviewDevice");
    if (!pane || !fit || !dev) return;
    if (pane.classList.contains("hidden") || !pane.clientWidth) return;
    const pad = 16;        // pane padding 8×2
    const chrome = 18;     // device padding 8×2 + border 2
    // reference＝左邊模擬器 canvas 的實際 CSS 闊度：兩邊畫面一樣大
    const refW = parseFloat((canvas && canvas.style.width) || "0") || 0;
    const byRef = refW > 0 ? refW / W : SCALE;
    const k = Math.max(0.5, Math.min(
      byRef,
      (pane.clientWidth - pad) / (W + chrome),
      (pane.clientHeight - pad) / (H + chrome),
      SCALE));
    fit.style.width = `${Math.max(1, Math.round((W + chrome) * k))}px`;
    fit.style.height = `${Math.max(1, Math.round((H + chrome) * k))}px`;
    dev.style.transform = `scale(${k.toFixed(4)})`;
  }

  // ── JSON 設計（舊工作副本）：套用到模擬 ─────────────────────
  async function applyJson() {
    let doc;
    try { doc = JSON.parse(jsonText()); } catch (e) { errToast("JSON 錯", e); return; }
    if (!doc || typeof doc !== "object" || !doc.root) {
      toast("頁面 JSON 要有 root 物件（firmware ui_design/pages 同一種 spec）", "err", 6000);
      return;
    }
    const fwp = LV.fw.pages.get(LV.pageId);
    if (fwp && LV.target) {                 // 項目復現 → 寫 <項目>/fw/<頁>.json
      fwp.doc = doc;
      fwp.meta = doc.meta || {};
      LV.dirty = false;
      updateDirty();
      render();
      fwLoadIntoSim(LV.pageId);             // 真 LVGL 即刻用新 JSON 重畫
      try {
        await api(`/api/lvgl/targets/${encodeURIComponent(LV.target.slug)}`
          + `/fw/${encodeURIComponent(LV.pageId)}`, {
          method: "PUT",
          headers: { "Content-Type": "application/json" },
          body: JSON.stringify({ doc }),
        });
        await loadFw(LV.target.slug);
        refreshPageSelect();
        fwChip();
        toast(`已寫入 fw/${LV.pageId}.json（真 LVGL 已重畫）`, "ok");
      } catch (e) { errToast("寫入復現失敗", e); }
      return;
    }
    // 未有項目復現 → 只改記憶體內的韌體內建設計（要用「設計版本／匯出」才落地）
    try {
      const p = LV.design.pages.find((x) => x.id === LV.pageId);
      if (!p) throw new Error("目前頁面唔喺設計內");
      p.doc = doc;
      p.meta = doc.meta || {};
      LV.pages.set(LV.pageId, p);
      LV.dirty = false;
      updateDirty();
      refreshPageSelect();
      render();
      toast("已套用到模擬", "ok");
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

  // ── 版面尺寸：canvas 等比填充 stage ────────────────────────
  function fitCanvas() {
    const stage = $("#lvglStage");
    if (!stage || !canvas) return;
    // 扣 stage padding（10×2）＋ device padding/border（8×2＋2），否則 CSS max-width
    // 會再夾一次 → 寬高比例變形
    const chrome = 20 + 18;
    const maxW = Math.max(160, stage.clientWidth - chrome);
    const maxH = Math.max(120, stage.clientHeight - chrome);
    const k = Math.max(0.5, Math.min(maxW / W, maxH / H, SCALE));
    canvas.style.width = `${Math.round(W * k)}px`;
    canvas.style.height = `${Math.round(H * k)}px`;
    // 真 LVGL iframe 跟同一個尺寸放大（fitWasm 讀 canvas.style.width）
    fitWasm();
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
  function isWasm() {
    const stage = $("#lvglStage");
    return !!(stage && stage.classList.contains("wasm"));
  }

  function wasmCall(name, args, types) {
    const f = $("#lvglWasmFrame");
    const w = f && f.contentWindow;
    if (!w || w.__lvready !== true || !w.Module || typeof w.Module.ccall !== "function") return false;
    try {
      w.Module.ccall(name, "number", types || [], args || []);
      return true;
    } catch (e) { return false; }
  }

  // wasm control harness 的內部狀態（sim_debug：bit0＝調整中）。wasm 未 ready → null。
  function wasmHarnessState() {
    const f = $("#lvglWasmFrame");
    const w = f && f.contentWindow;
    try {
      if (w && w.__lvready === true && w.Module &&
          typeof w.Module.ccall === "function") {
        return Number(w.Module.ccall("sim_debug", "number", [], [])) || 0;
      }
    } catch (e) { /* wasm 未 ready */ }
    return null;
  }

  // 左邊四個操作（按鈕同鍵盤共用同一個入口）——**全部入真 LVGL wasm**。
  // 「返回」喺唔係調整中時當成換頁（返 history 上一頁），唔可以俾 sim_back 食咗。
  function simOp(op) {
    if (op === "rot-") { wasmCall("sim_rotary", [-1], ["number"]); return; }
    if (op === "rot+") { wasmCall("sim_rotary", [1], ["number"]); return; }
    if (op === "confirm") { wasmCall("sim_confirm"); return; }
    if (op === "back") {
      const st = wasmHarnessState();
      if (st !== null && (st & 1)) { wasmCall("sim_back"); return; }
      goBack();
      return;
    }
  }

  // ── 項目復現 → wasm ────────────────────────────────────────
  // 真 LVGL wasm 內建只係韌體那一套 ui_design/pages；項目自己的復現就喺執行期
  // 寫入它的 MEMFS（/data/pages/<id>.json），再叫 sim_load_page 重畫 —— 唔需要
  // 重新編譯 wasm，所以每個項目都可以有自己一套真實復現。
  async function loadFw(slug) {
    LV.fw = { start: null, bind: {}, pages: new Map(), summary: null };
    if (!slug) return LV.fw;
    try {
      const j = await api(`/api/lvgl/targets/${encodeURIComponent(slug)}/fw`);
      const fw = j.fw || {};
      LV.fw = {
        start: fw.start || null,
        bind: fw.bind || {},
        pages: new Map((fw.pages || []).map((p) => [p.id, p])),
        summary: fw.summary || null,
      };
    } catch (e) {
      errToast("讀取項目復現失敗", e);
    }
    return LV.fw;
  }

  // 把目前項目的復現頁全部寫入 wasm MEMFS。
  // 回傳 Map<原頁面id, wasm 內實際頁面id>；wasm 未 ready 回傳 null（呼叫方自己重試）。
  let fwInjectSig = "";              // 同一份內容唔重複寫（切頁／切項目都省）
  let fwInjectMap = null;
  const fwInjectWarned = new Set();  // 同一頁同一內容只警告一次（重試唔會洗版）

  function hash36(str) {
    let h = 2166136261;
    for (let i = 0; i < str.length; i++) {
      h ^= str.charCodeAt(i);
      h = Math.imul(h, 16777619);
    }
    return (h >>> 0).toString(36);
  }

  // 寫一個檔入 MEMFS。注意：新版 emscripten 的 FS_unlink 收**完整路徑**，
  // 只有舊版 legacy 簽名才收 (parent, name)。兩種都試，唔好靠死一種
  // （用錯簽名會拋「Is a directory」→ 檔案刪唔走 → createDataFile 拋 File exists）。
  function wasmFsWrite(M, dir, name, json) {
    const bytes = new TextEncoder().encode(json);
    try { M.FS_unlink(`${dir}/${name}`); }
    catch (e) { try { M.FS_unlink(dir, name); } catch (e2) { /* 唔存在 */ } }
    try {
      M.FS_createDataFile(dir, name, bytes, true, true);
      return { ok: true, id: name.replace(/\.json$/, "") };
    } catch (e) {
      // 真係刪唔走（例如 preloaded 檔）→ 用內容 hash 做另一個名，保證唔會撞
      const alt = `${name.replace(/\.json$/, "")}__${hash36(json)}`;
      try { M.FS_unlink(`${dir}/${alt}.json`); }
      catch (e2) { try { M.FS_unlink(dir, `${alt}.json`); } catch (e3) { /* 唔存在 */ } }
      try {
        M.FS_createDataFile(dir, `${alt}.json`, bytes, true, true);
        return { ok: true, id: alt, fallback: true };
      } catch (e4) {
        return { ok: false, err: e4 };
      }
    }
  }

  function wasmInject() {
    const f = $("#lvglWasmFrame");
    const w = f && f.contentWindow;
    if (!w || w.__lvready !== true || !w.Module ||
        typeof w.Module.FS_createDataFile !== "function") {
      fwInjectSig = "";             // wasm 重載過（MEMFS 清空）→ 下次一定要重寫
      fwInjectMap = null;
      return null;
    }
    const M = w.Module;
    const dir = "/data/pages";
    try { M.FS_createPath("/", "data/pages", true, true); } catch (e) { /* 已存在 */ }
    const entries = [...LV.fw.pages].map(([id, p]) => [id, JSON.stringify(p.doc)]);
    const sig = `${LV.target?.slug || ""}|`
      + hash36(entries.map(([id, j]) => `${id}:${hash36(j)}`).join(","));
    if (sig === fwInjectSig && fwInjectMap) return fwInjectMap;
    const map = new Map();
    for (const [id, json] of entries) {
      const r = wasmFsWrite(M, dir, `${id}.json`, json);
      if (!r.ok) {
        const key = `${LV.target?.slug || ""}/${id}/${hash36(json)}`;
        if (!fwInjectWarned.has(key)) {
          fwInjectWarned.add(key);
          errToast(`復現頁 ${id} 寫入 wasm 失敗`, r.err);
        }
        continue;
      }
      if (r.fallback) logLine(`LVGL：${id} 用後備檔名 ${r.id} 入 wasm（preloaded 檔刪唔走）`, "warn");
      map.set(id, r.id);
    }
    fwInjectSig = sig;
    fwInjectMap = map;
    return map;
  }

  function fwLoadIntoSim(fwId, tries) {
    if (!fwId || !isWasm() || !LV.fw.pages.size) return;
    const map = wasmInject();
    if (map === null) {                    // wasm 未 ready → 靜靜等，唔好洗版
      if ((tries || 0) < 24) setTimeout(() => fwLoadIntoSim(fwId, (tries || 0) + 1), 250);
      return;
    }
    const realId = map.get(fwId);
    if (!realId) return;                   // 該頁寫唔入（已警告過一次）
    if (wasmCall("sim_load_page", [realId], ["string"])) return;
    if ((tries || 0) < 24) setTimeout(() => fwLoadIntoSim(fwId, (tries || 0) + 1), 250);
  }

  // 真 LVGL wasm build（2026-12-09：通用 interpreter——所有復現頁都有
  // focus／scroll／四操作；唔再係控制面板專用 harness）。
  const WASM_SRC = "/static/wasm/lvgl/index_20261209e.html?w=320&h=240";

  // 左 pane 只有真 LVGL：第一次叫就載入 iframe，之後換頁只叫 sim_load_page。
  function showWasm() {
    const stage = $("#lvglStage"), f = $("#lvglWasmFrame");
    if (!stage || !f) return;
    const first = !f.getAttribute("src");
    stage.classList.add("wasm");
    if (first) f.src = WASM_SRC;
    fitWasm();
  }

  // 真 LVGL 畫面尺寸跟 fitCanvas() 算出的可用大小（同以前 JS canvas 一樣），
  // 唔會係 320×240 細細塊；iframe 內嗰塊 SDL canvas 用 CSS 放大＋pixelated。
  function fitWasm() {
    const f = $("#lvglWasmFrame");
    if (!f || !f.contentWindow) return;
    try {
      const d = f.contentDocument;
      if (!d || !d.body) return;
      const refW = parseFloat((canvas && canvas.style.width) || "0") || 0;
      const stageW = $("#lvglStage")?.clientWidth || 0;
      const stageH = $("#lvglStage")?.clientHeight || 0;
      const k = refW > 0 ? refW / W
        : Math.max(1, Math.min((stageW - 40) / W, (stageH - 40) / H, SCALE));
      let st = d.getElementById("dsh-wasm-style");
      if (!st) {
        st = d.createElement("style");
        st.id = "dsh-wasm-style";
        d.head.appendChild(st);
      }
      st.textContent =
        "html,body{margin:0;width:100%;height:100%;overflow:hidden;background:#07080C}"
        + "body{display:flex;align-items:center;justify-content:center}"
        + `#canvas{width:${Math.round(W * k)}px !important;`
        + `height:${Math.round(H * k)}px !important;`
        + "image-rendering:pixelated;display:block}";
    } catch (e) { /* iframe 未載入／未 ready */ }
  }

  function bindUI() {
    ensureEditor();

    // 模擬操作（按鈕同鍵盤都經 simOp → 真 LVGL wasm）
    $$("[data-lvsim]").forEach((b) => b.addEventListener("click", () => {
      simOp(b.dataset.lvsim);
    }));

    // 真機操作
    $$("[data-lvhw]").forEach((b) => b.addEventListener("click", () => {
      const op = b.dataset.lvhw;
      if (op === "rot-") hwRotate(-1);
      else if (op === "rot+") hwRotate(1);
      else if (op === "confirm") hwVbtn(1);
      else if (op === "back") hwVbtn(0);
    }));

    // wasm iframe：載入完注入縮放 style（同 canvas 一樣大）＋聽焦點／action
    const wasmFrame = $("#lvglWasmFrame");
    if (wasmFrame) wasmFrame.addEventListener("load", () => fitWasm());
    window.addEventListener("message", (ev) => {
      const f = $("#lvglWasmFrame");
      if (!f || !ev.source || ev.source !== f.contentWindow) return;
      const d = ev.data;
      if (!d || d.type !== "dsh-lvgl") return;
      if (d.kind === "focus") {
        LV.wasmFocus = {
          index: Number(d.index) || 0,
          count: Number(d.count) || 0,
          id: String(d.id || ""),
        };
        updateWasmFocusLine();
        return;
      }
      if (d.kind === "action") {
        const action = String(d.action || "");
        const arg = d.arg ? String(d.arg) : null;
        if (!action) return;
        if (action === "page.enter") { enterPage(arg); return; }
        if (action === "page.back" || action === "back") { goBack(); return; }
        if (action === "page.home") { goHome(); return; }
        // 其他 action（pixel.mode.select／theme.toggle／osd.toggle…）交 JS 處理
        runAction({ action, arg }, null);
      }
    });
    $("#lvglPageSel").addEventListener("change", (e) => {
      const fwId = e.target.value;
      if (!fwId) return;
      // 左邊換頁 → 右邊跟去對應的 HTML 分頁（有綁定才換）
      showSimPage(fwId, { syncRight: true });
    });
    $("#lvglThemeSel").addEventListener("change", (e) => {
      LV.themeMode = e.target.value;
      render();
    });
    $("#lvglReload").addEventListener("click", () => reloadAll());

    // JSON 設計 tab（只掃 JSON 模式入面；HTML 項目的分頁 tab 係另一組）
    $$("#lvglJsonMode .lvgl-tabs .tab[data-lvtab]").forEach((t) =>
      t.addEventListener("click", () => setTab(t.dataset.lvtab)));

    // JSON 工作副本
    $("#lvglApply").addEventListener("click", applyJson);
    $("#lvglFormat").addEventListener("click", () => {
      try { setJsonText(fmtJson(JSON.parse(jsonText()))); }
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

    // ── HTML 設計目標：項目（一整個設計）＋ 項目內分頁 ──
    $("#lvglTargetSel").addEventListener("change", (e) => selectTarget(e.target.value));
    $("#lvglPreviewProjectSel").addEventListener("change", (e) => selectTarget(e.target.value));
    const projSel = $("#lvglProjSel");
    if (projSel) projSel.addEventListener("change", (e) => selectTarget(e.target.value));
    const projAdd = $("#lvglProjAdd");
    if (projAdd) projAdd.addEventListener("click", () => createTarget());
    // ── 項目復現（一個項目一套 LVGL 復現）──
    const fwAdd = $("#lvglFwAdd");
    if (fwAdd) fwAdd.addEventListener("click", createFwPage);
    const fwImp = $("#lvglFwImport");
    if (fwImp) fwImp.addEventListener("click", () => importFw("ui_design"));
    const fwDel = $("#lvglFwDelete");
    if (fwDel) fwDel.addEventListener("click", deleteFwPage);
    // 未復現空狀態裡面同一組動作
    const nfAdd = $("#lvglNoFwAdd");
    if (nfAdd) nfAdd.addEventListener("click", createFwPage);
    const nfImp = $("#lvglNoFwImport");
    if (nfImp) nfImp.addEventListener("click", () => importFw("ui_design"));
    const nfJson = $("#lvglNoFwJson");
    if (nfJson) nfJson.addEventListener("click", () =>
      setRightMode("json", { quiet: false }));
    $("#lvglPreviewPageSel").addEventListener("change", (e) => selectTargetPage(e.target.value));
    $("#lvglPreviewNewProject").addEventListener("click", createTarget);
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
      if (e.key === "ArrowLeft" || e.key === "ArrowUp") { e.preventDefault(); simOp("rot-"); }
      else if (e.key === "ArrowRight" || e.key === "ArrowDown") { e.preventDefault(); simOp("rot+"); }
      else if (e.key === "Enter" || e.key === " ") { e.preventDefault(); simOp("confirm"); }
      else if (e.key === "Escape" || e.key === "Backspace") { e.preventDefault(); simOp("back"); }
    });

    // 操作只有四個（旋鈕 ◀／▶、確認、返回）：canvas 唔接受滑鼠點擊，
    // 同舊項目 encoder 操作一致；鍵盤 ←→／Enter／Esc 係同一組操作。
    // 網址本身就可以換項目／分頁（貼條 link 去地址欄即刻轉，唔需要 reload）
    window.addEventListener("hashchange", () => {
      if (state.view !== "lvgl") return;
      applyDeepLink();
    });
    window.addEventListener("resize", () => {
      if (state.view !== "lvgl") return;
      fitCanvas();
      fitPreview();
    });

    // 離開頁面前提醒未儲存的 HTML 目標改動（外殼嘅 handler 只理 IDE／檔案）
    window.addEventListener("beforeunload", (e) => {
      if (!LV.targetDirty) return;
      e.preventDefault();
      e.returnValue = "";
    });
  }

  // ── 載入／重載設計 ─────────────────────────────────────────
  async function loadFonts() {
    if (F.zh && F.icon) return;
    if (!window.LVFontLib) throw new Error("字型庫（78-lvfont.js）未載入");
    const [zh, icon, zh_s] = await Promise.all([
      window.LVFontLib.loadBinFont("/api/lvgl/font?role=zh", "zh_hant_16"),
      window.LVFontLib.loadBinFont("/api/lvgl/font?role=icon", "icons_16"),
      // zh_s 係 12 px 細字（221 字）；舊 server 冇呢個 role 就 fallback 去 zh。
      window.LVFontLib.loadBinFont("/api/lvgl/font?role=zh_s", "zh_hant_12")
        .catch(() => null),
    ]);
    F.zh = zh;
    F.icon = icon;
    F.zh_s = zh_s || zh;
  }
  async function reloadDesign({ quiet = false } = {}) {
    const j = await api("/api/lvgl/design");
    if (!j.ok) throw new Error("design API 失敗");
    LV.design = j;
    LV.pages = new Map(j.pages.map((p) => [p.id, p]));
    if (!LV.fw.pages.has(LV.pageId)) LV.pageId = j.start || j.pages[0]?.id;
    LV.themeMode = "light";
    LV.history = [];
    LV.focus = 0;
    LV.edit = false;
    LV.rowOverrides.clear();
    LV.switches.clear();
    LV.sliders.clear();
    const dir = $("#lvglUiDir");
    if (dir) dir.textContent = (j.ui_dir || "ui_design/") + "/";
    $("#lvglThemeSel").value = LV.themeMode;
    refreshPageSelect();
    syncEditor();
    render();
    if (!quiet) {
      toast(`已重新載入 ${j.pages.length} 頁（${j.ui_dir || "ui_design"}）`, "ok", 5000);
      logLine(`LVGL Studio：重新載入設計（${j.pages.length} 頁）`, "info");
    }
  }

  // 頂部 ⟳：韌體內建設計 + 目前項目的復現一齊重讀
  async function reloadAll() {
    try {
      await reloadDesign({ quiet: true });
      await reloadTargets();
      if (LV.target) {
        updateTargetHint(`已重新載入：${LV.target.name}`
          + `（復現 ${LV.fw.pages.size} 頁）`);
      }
      toast("已重新載入設計／復現", "ok", 4000);
    } catch (e) { errToast("重新載入失敗", e); }
  }

  // ── 生命週期 ───────────────────────────────────────────────
  async function boot() {
    if (LV.booted) return;
    if (LV.booting) return LV.booting;
    LV.booting = (async () => {
      ensureCtx();
      if (!canvas || !ctx) throw new Error("找不到 #lvglScreen canvas");
      bindUI();
      showWasm();               // 左 pane 永遠真 LVGL（wasm）
      try {
        await loadFonts();
      } catch (e) {
        // 字型唔得唔應該令成個 view 死；畫不出文字但 controls／JSON 仍可用
        toast(`真機字型載入失敗：${e.message}`, "warn", 8000);
      }
      await reloadDesign({ quiet: true });
      setRightMode(LV.mode, { quiet: true });
      fitCanvas();
      syncConnection();
      if (!LV.timer) {
        LV.timer = setInterval(() => {
          if (state.view !== "lvgl") return;
          LV.uptime++;
          const kb = heapBytes() / 1024;
          LV.heapHist.push(kb);
          if (LV.heapHist.length > 64) LV.heapHist.shift();
          render();
        }, 1000);
      }
      LV.booted = true;
    })().catch((e) => {
      toast(`LVGL Studio 載入失敗：${e.message}`, "err", 9000);
    }).finally(() => { LV.booting = null; });
    return LV.booting;
  }

  async function onShow() {
    await boot();
    // 入 view 時 layout 先有尺寸：再 fit 一次 + CodeMirror refresh
    fitCanvas();
    // 網址（#lvgl?t=…&p=…）任何右邊模式都要跟：URL 係「我們而家做邊個項目／
    // 邊頁」的唯一來源。之前 JSON 模式會跳過，貼 link 入去會去錯頁。
    await ensureTargets();
    await applyDeepLink();
    if (LV.mode === "json") {
      if (LV.cm) setTimeout(() => LV.cm.refresh(), 0);
    } else {
      if (LV.mode === "edit" && LV.cmHtml) setTimeout(() => LV.cmHtml.refresh(), 0);
      if (LV.mode === "preview") { renderPreview(); requestAnimationFrame(fitPreview); }
    }
    syncConnection();
    updateDirty();
  }

  // 載入完成後如果 view 已經係 lvgl（deep link 經 switchView 會自己叫 onShow，
  // 呢個 fallback 針對 script 次序／重載）
  return { onShow, syncConnection, reload: reloadDesign };
})();
