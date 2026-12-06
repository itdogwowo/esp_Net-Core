// ESP LVGL Studio：左邊用真機 .bin 字型 + canvas 模擬 ui_design JSON；
// 右邊係設計目標（可改 JSON／元件樹／儲存版本）；底部真機與模擬操作分開。
import { loadBinFont } from "lvfont";

const W = 320, H = 240, SCALE = 2;
const $ = (s) => document.querySelector(s);
const $$ = (s) => [...document.querySelectorAll(s)];
const canvas = $("#screen");
const ctx = canvas.getContext("2d");

const state = {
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
  connected: false,
  device: null,
  dirty: false,
  rowOverrides: new Map(), // `${page}:${listId}:${rowId}` → scroll offset
  switches: new Map(),
  sliders: new Map(),
};

let fonts = {};

const fmtMoney = () => new Date().toLocaleTimeString();
function toast(msg, kind = "info") {
  const el = $("#toast");
  el.textContent = msg;
  el.classList.remove("hidden");
  clearTimeout(el._t);
  el._t = setTimeout(() => el.classList.add("hidden"), 2600);
}

function color(v, def) {
  const th = state.design?.themes?.[state.themeMode] || state.design?.themes?.light || {};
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
  const th = state.design?.themes?.[state.themeMode] || {};
  return Number(th.radii?.[v] ?? def);
}
function iconGlyph(name) {
  const v = state.design?.icons?.[name];
  if (!v) return "";
  const n = typeof v === "string" ? parseInt(v, 0) : Number(v);
  return Number.isFinite(n) ? String.fromCodePoint(n) : "";
}
function pageDoc() { return state.pages.get(state.pageId)?.doc; }
function pageMeta() { return state.pages.get(state.pageId)?.meta || {}; }
function font(role) { return role === "icon" ? fonts.icon : fonts.zh; }

// ── 狀態值（模擬）────────────────────────────────────────────
function heapBytes() {
  const t = state.uptime;
  return 98500 + Math.round(Math.sin(t / 9) * 900 + Math.sin(t / 3.1) * 240);
}
function stateValue(key) {
  switch (key) {
    case "sys.heap": return String(heapBytes());
    case "sys.uptime": return String(state.uptime);
    case "sys.frame_ms": return "20";
    case "sys.fw": return "sim";
    case "sys.idf": return "v6.1.1";
    case "dev.id": return "0x9830";
    case "dev.mac": return "68:EE:8F:41:98:30";
    case "net.wifi.enable": return state.wifi ? "1" : "0";
    case "net.wifi.ssid": return "NCSD-9830";
    case "net.hostname": return "ncp-9830";
    case "ui.page": return state.pageId;
    case "disp.brightness": return String(state.brightness);
    case "net.links": return String((state.design?.items?.["nc4.links"] || []).length);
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
  const k = `${state.pageId}:${n.id}`;
  if (state.switches.has(k)) return state.switches.get(k);
  if (n.bind?.checked != null) {
    const v = bindText(n.bind.checked);
    return v === "1" || v === "true";
  }
  return !!n.checked;
}
function sliderValue(n) {
  const k = `${state.pageId}:${n.id}`;
  if (state.sliders.has(k)) return state.sliders.get(k);
  if (n.bind?.value != null) {
    const v = Number(bindText(n.bind.value));
    return Number.isFinite(v) ? v : 50;
  }
  return num(n.value, 0);
}
function chartSeries(n) {
  const raw = state.heapHist.slice(-num(n.points, 32));
  return raw.map((v) => Math.max(0, Math.min(num(n.range_max, 120), v)));
}

// ── 版面：先把 JSON 樹算成絕對座標，再畫 ────────────────────
function measure(n, node) {
  const f = font(n.font || "zh");
  const text = labelText(n);
  const m = f ? f.measure(text) : { w: text.length * 8, h: 18 };
  return { w: n.w ?? m.w, h: n.h ?? (f ? f.lineHeight : 18) };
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
      const m = measure(n, box);
      box.w = m.w; box.h = m.h;
      break;
    }
    case "icon": {
      const f = fonts.icon;
      box.w = n.w ?? (f ? f.measure(iconGlyph(n.glyph)) : 16);
      box.h = n.h ?? (f ? f.lineHeight : 16);
      break;
    }
    case "button": box.w = num(n.w, 80); box.h = num(n.h, 32); break;
    case "switch": box.w = num(n.w, 44); box.h = num(n.h, 24); break;
    case "slider": box.w = num(n.w, 160); box.h = num(n.h, 16); break;
    case "bar": box.w = num(n.w, 160); box.h = num(n.h, 12); break;
    case "list": {
      const items = state.design?.items?.[n.items] || [];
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
  for (const c of n.children || []) {
    layoutNode(c, box.x, box.y, box, box.children);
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

// ── 動作 ───────────────────────────────────────────────────
function normAction(a, itemId) {
  if (!a) return null;
  if (typeof a === "string") return { action: a, arg: null };
  const action = a.action || a.name;
  if (!action) return null;
  return { action, arg: a.arg ?? itemId ?? null };
}
function enterPage(id) {
  if (!id || !state.pages.has(id)) { toast(`頁面 ${id} 唔存在`, "err"); return; }
  if (state.pageId) state.history.push(state.pageId);
  state.pageId = id;
  state.focus = 0;
  state.edit = false;
  $("#pageSel").value = id;
  syncEditor();
  render();
}
function goBack() {
  if (state.edit) { state.edit = false; render(); return; }
  if (!state.history.length) return;
  state.pageId = state.history.pop();
  state.focus = 0;
  $("#pageSel").value = state.pageId;
  syncEditor();
  render();
}
function goHome() {
  state.history = [];
  state.focus = 0;
  state.pageId = state.design.start || state.design.pages[0]?.id;
  $("#pageSel").value = state.pageId;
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
      state.themeMode = state.themeMode === "light" ? "dark" : "light";
      $("#themeSel").value = state.themeMode;
      render();
      break;
    case "theme.set":
      if (a.arg === "dark" || a.arg === "light") {
        state.themeMode = a.arg; $("#themeSel").value = a.arg; render();
      }
      break;
    case "brightness.set": {
      const v = Math.max(0, Math.min(100, Number(a.arg)));
      if (Number.isFinite(v)) {
        state.brightness = v;
        for (const [k] of state.sliders) if (k.endsWith(":bright_sl")) state.sliders.delete(k);
        render();
      }
      break;
    }
    case "osd.toggle": state.osd = !state.osd; toast(`模擬 OSD ${state.osd ? "ON" : "OFF"}`); break;
    case "wifi.toggle": state.wifi = !state.wifi; render(); break;
    default: toast(`模擬：${a.action}${a.arg ? " [" + a.arg + "]" : ""}`);
  }
}
function activateFocused() {
  const it = state.nav[state.focus];
  if (!it) return;
  if (it.kind === "slider") { state.edit = !state.edit; render(); return; }
  if (it.kind === "switch") {
    const k = `${state.pageId}:${it.id}`;
    state.switches.set(k, !switchChecked(it.node));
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
  if (state.edit) {
    const it = state.nav[state.focus];
    if (it?.kind === "slider") {
      const k = `${state.pageId}:${it.id}`;
      const v = Math.max(0, Math.min(100, sliderValue(it.node) + d));
      state.sliders.set(k, v);
      const a = normAction(it.node.on_change, null);
      if (a?.action === "brightness.set") {
        state.brightness = v;
        for (const [kk] of state.sliders) if (kk !== k && kk.endsWith(":bright_sl")) state.sliders.delete(kk);
      }
      render();
      return;
    }
  }
  if (!state.nav.length) return;
  state.focus = (state.focus + d + state.nav.length) % state.nav.length;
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
  const f = fonts.icon;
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
    const m = f.measure(text);
    ctx.fillStyle = fg;
    f.draw(ctx, text, bx.x + (bx.w - m.w) / 2, bx.y + (bx.h - f.lineHeight) / 2, fg);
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
  const off = state.rowOverrides.get(`${state.pageId}:${listId}`) || 0;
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
    const ff = fonts.icon;
    if (ff && row.item.icon) {
      ctx.fillStyle = color("text2");
      ff.draw(ctx, iconGlyph(row.item.icon) || "", row.x + 8, y + (row.h - ff.lineHeight) / 2, color("text2"));
    }
    const fz = fonts.zh;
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
function drawBox(bx, doc) {
  const n = bx.node;
  switch (n.type) {
    case "screen":
      ctx.fillStyle = color(n.style?.bg, "bg");
      ctx.fillRect(0, 0, W, H);
      break;
    case "obj": {
      const st = n.style || {};
      rrect(bx.x, bx.y, bx.w, bx.h, radius(st.radius, 0));
      ctx.fillStyle = color(st.bg, "surface"); ctx.fill();
      if (num(st.border, 0) > 0) {
        ctx.strokeStyle = color(st.border_color, "border");
        ctx.lineWidth = num(st.border, 1);
        ctx.stroke();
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
  for (const c of bx.children) drawBox(c, doc);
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
  // 跟 runtime：list rows 喺 build 時自動入 nav，之後才 append 頁面 nav 表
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
  state.nav = nav;
  if (state.focus >= nav.length) state.focus = Math.max(0, nav.length - 1);
  // 焦點喺 list 外面時，計 scroll offset
  const it = nav[state.focus];
  if (it?.kind === "listrow") {
    const lb = listBoxes.find((b) => (b.listId || b.node.id) === it.listId);
    if (lb && it.rect) {
      let off = state.rowOverrides.get(`${state.pageId}:${it.listId}`) || 0;
      const rel = it.rect.y - off - lb.y;
      if (rel < 0) off += rel;
      else if (rel + it.rect.h > lb.h) off += rel + it.rect.h - lb.h;
      const fixed = Math.max(0, off);
      state.rowOverrides.set(`${state.pageId}:${it.listId}`, fixed);
      // 令 focus 框／點擊都跟住捲動後嘅位置
      for (const nv of nav) {
        if (nv.kind === "listrow" && nv.listId === it.listId && nv.rect) {
          nv.rect = { ...nv.rect, y: nv.rect.y - fixed };
        }
      }
    }
  }
  state.focusRect = it?.rect || null;
}
function render() {
  if (!state.design || !state.pageId) return;
  const doc = pageDoc();
  if (!doc) return;
  ctx.setTransform(SCALE, 0, 0, SCALE, 0, 0);
  ctx.clearRect(0, 0, W, H);
  const layout = layoutPage(doc);
  // scroll offset 要用上一版 focus 先知道；先 build 再畫再 build 一次（兩次都便宜）
  buildNav(layout);
  const doc2 = pageDoc();
  const layout2 = layoutPage(doc2);
  drawBox(layout2.root, doc2);
  buildNav(layout2);
  // focus outline
  const fr = state.focusRect;
  if (fr) {
    ctx.save();
    ctx.strokeStyle = state.edit ? color("warning", "warning") : color("primary", "primary");
    ctx.lineWidth = 2;
    rrect(fr.x - 2, fr.y - 2, fr.w + 4, fr.h + 4, Math.max(4, radius(doc2.root?.style?.radius, 6)));
    ctx.stroke();
    ctx.restore();
  }
  // header meta/status
  const m = pageMeta();
  $("#pageMeta").textContent = `${m.title || state.pageId} · ${W}×${H}`;
  const it = state.nav[state.focus];
  $("#focusInfo").textContent = it
    ? `焦點 ${state.focus + 1}/${state.nav.length}：${it.id}（${it.kind}${state.edit ? " · 編輯中" : ""}）${it.item?.title ? " · " + it.item.title : ""}`
    : "焦點：—（此頁冇可聚焦元件）";
  $("#historyInfo").textContent = `history ${state.history.length}｜theme ${state.themeMode}`;
  renderTree(layout2);
}

// ── 右側：元件樹／JSON ─────────────────────────────────────
function renderTree(layout) {
  const root = $("#tree");
  if (!root) return;
  const lines = [];
  walk(layout.root, (bx) => {
    const n = bx.node;
    lines.push(`<div class="row" data-x="${bx.x}" data-y="${bx.y}">
      <span class="type">${n.type}</span>
      <span class="id">${bx.id || ""}</span>
      <span class="pos">x${Math.round(bx.x)} y${Math.round(bx.y)} · ${Math.round(bx.w)}×${Math.round(bx.h)}</span>
      <span class="pos">${(n.text || n.glyph || n.items || n.source || "").toString().slice(0, 24)}</span>
    </div>`);
  });
  root.innerHTML = lines.join("");
}
function syncEditor() {
  const doc = pageDoc();
  if (!doc) return;
  $("#jsonEditor").value = JSON.stringify(doc, null, 2);
  state.dirty = false;
  updateDirty();
}
function updateDirty() {
  const b = $("#dirtyBadge");
  b.textContent = state.dirty ? "有未套用修改" : "已同步";
  b.className = "badge" + (state.dirty ? " dirty" : "");
}
function refreshPageSelect() {
  const sel = $("#pageSel");
  sel.innerHTML = "";
  for (const p of state.design.pages) {
    const o = document.createElement("option");
    o.value = p.id;
    o.textContent = `${p.meta?.order ?? ""} ${p.meta?.title || p.id}`;
    sel.appendChild(o);
  }
  sel.value = state.pageId;
}

// ── 設計版本 ───────────────────────────────────────────────
function currentDesignSnapshot() {
  return {
    themeMode: state.themeMode,
    start: state.design.start,
    pages: state.design.pages.map((p) => ({ path: p.path, doc: p.doc })),
  };
}
async function loadDesigns() {
  const box = $("#designList");
  try {
    const j = await (await fetch("/api/lvgl/designs")).json();
    if (!j.designs?.length) {
      box.innerHTML = `<div class="muted">尚未儲存任何設計版本</div>`;
      return;
    }
    box.innerHTML = "";
    for (const d of j.designs) {
      const row = document.createElement("div");
      row.className = "design-item";
      row.innerHTML = `<span class="name">${d.name}</span>
        <span class="meta">${d.pages} pages · ${new Date((d.saved_at || 0) * 1000).toLocaleString()}</span>
        <span class="grow"></span>`;
      const load = document.createElement("button");
      load.className = "btn sm"; load.textContent = "載入";
      load.onclick = () => loadSavedDesign(d.file);
      const del = document.createElement("button");
      del.className = "btn ghost sm"; del.textContent = "刪除";
      del.onclick = () => deleteSavedDesign(d.file);
      row.append(load, del);
      box.appendChild(row);
    }
  } catch (e) {
    box.innerHTML = `<div class="muted">讀取設計清單失敗：${e.message}</div>`;
  }
}
async function saveDesign() {
  const name = $("#designName").value.trim();
  if (!name) { toast("先輸入設計名", "err"); return; }
  try {
    const r = await fetch("/api/lvgl/designs", {
      method: "POST", headers: { "Content-Type": "application/json" },
      body: JSON.stringify({ name, design: currentDesignSnapshot() }),
    });
    const j = await r.json();
    if (!r.ok) throw new Error(j.detail?.msg || j.detail || `HTTP ${r.status}`);
    toast(`已儲存：${j.path}`);
    loadDesigns();
  } catch (e) { toast(`儲存失敗：${e.message}`, "err"); }
}
async function loadSavedDesign(file) {
  try {
    const j = await (await fetch(`/api/lvgl/designs/${encodeURIComponent(file)}`)).json();
    const design = j.design?.design;
    if (!design) throw new Error("檔案冇 design");
    for (const saved of design.pages || []) {
      const p = state.design.pages.find((x) => x.path === saved.path);
      if (p) p.doc = saved.doc;
    }
    state.themeMode = design.themeMode || "light";
    $("#themeSel").value = state.themeMode;
    state.history = [];
    state.focus = 0;
    state.pageId = state.design.start;
    $("#pageSel").value = state.pageId;
    syncEditor();
    render();
    toast(`已載入設計：${j.design?.name || file}`);
  } catch (e) { toast(`載入失敗：${e.message}`, "err"); }
}
async function deleteSavedDesign(file) {
  if (!confirm(`刪除設計 ${file}？`)) return;
  await fetch(`/api/lvgl/designs/${encodeURIComponent(file)}`, { method: "DELETE" });
  loadDesigns();
}

// ── 真機操作（同模擬分開）──────────────────────────────────
async function pollConnection() {
  try {
    const j = await (await fetch("/api/info")).json();
    state.sim = !!j.sim;
    state.connected = !!j.connected && !j.sim;   // 真機硬件操作只對實板開放
    state.device = j.device || null;
    const b = $("#connBadge");
    b.textContent = j.connected ? (j.sim ? "已連線（模擬裝置）" : "已連線實板") : "未連線";
    b.className = "badge " + (j.connected ? "on" : "off");
    $$("[data-hw]").forEach((x) => { x.disabled = !state.connected; });
    $("#hwHint").textContent = state.connected
      ? "會直接送 0x1401 HW_CTL 去實板；同左邊模擬完全分開"
      : (j.sim ? "現在係模擬裝置：真機操作不可用（要去 WebMaster 連實板）"
               : "未連線：先去 WebMaster 連線");
  } catch (_) { /* server 未起 */ }
}
async function hwSend(type, id, label, value) {
  if (!state.connected) { toast("真機未連線", "err"); return; }
  try {
    const r = await fetch("/api/lvgl/hw", {
      method: "POST", headers: { "Content-Type": "application/json" },
      body: JSON.stringify({ type, id, label, value }),
    });
    const j = await r.json();
    if (!r.ok) throw new Error(j.detail || `HTTP ${r.status}`);
  } catch (e) { toast(`真機操作失敗：${e.message}`, "err"); }
}
async function hwRotate(d) {
  await hwSend(0xFE, 0, "enc_delta", d < 0 ? 0xFFFF : 1);
}
async function hwVbtn(id) {
  await hwSend(8, id, "vbtn", 0);
  setTimeout(() => hwSend(8, id, "vbtn", 1), 90);
}

// ── 事件 ───────────────────────────────────────────────────
function bindUI() {
  $$("[data-sim]").forEach((b) => b.addEventListener("click", () => {
    const op = b.dataset.sim;
    if (op === "rot-") rotate(-1);
    else if (op === "rot+") rotate(1);
    else if (op === "confirm") activateFocused();
    else if (op === "back") goBack();
  }));
  $$("[data-hw]").forEach((b) => b.addEventListener("click", () => {
    const op = b.dataset.hw;
    if (op === "rot-") hwRotate(-1);
    else if (op === "rot+") hwRotate(1);
    else if (op === "confirm") hwVbtn(1);
    else if (op === "back") hwVbtn(0);
  }));
  $("#pageSel").addEventListener("change", (e) => {
    state.pageId = e.target.value;
    state.history = [];
    state.focus = 0;
    state.edit = false;
    syncEditor();
    render();
  });
  $("#themeSel").addEventListener("change", (e) => { state.themeMode = e.target.value; render(); });
  $("#btnReload").addEventListener("click", () => location.reload());
  $$(".tab").forEach((t) => t.addEventListener("click", () => {
    $$(".tab").forEach((x) => x.classList.toggle("on", x === t));
    $$(".tabpane").forEach((p) => p.classList.toggle("hidden", p.dataset.pane !== t.dataset.tab));
    if (t.dataset.tab === "designs") loadDesigns();
  }));
  $("#btnApply").addEventListener("click", () => {
    try {
      const doc = JSON.parse($("#jsonEditor").value);
      const p = state.design.pages.find((x) => x.id === state.pageId);
      p.doc = doc;
      state.dirty = false;
      updateDirty();
      // 頁面 meta/id 可能改咗 → 更新 select
      state.pages.set(state.pageId, p);
      render();
      toast("已套用到模擬");
    } catch (e) { toast(`JSON 錯：${e.message}`, "err"); }
  });
  $("#jsonEditor").addEventListener("input", () => { state.dirty = true; updateDirty(); });
  $("#btnFormat").addEventListener("click", () => {
    try { $("#jsonEditor").value = JSON.stringify(JSON.parse($("#jsonEditor").value), null, 2); }
    catch (e) { toast(`JSON 錯：${e.message}`, "err"); }
  });
  $("#btnRevert").addEventListener("click", syncEditor);
  $("#btnSaveDesign").addEventListener("click", saveDesign);
  $("#btnExport").addEventListener("click", () => {
    const blob = new Blob([JSON.stringify(currentDesignSnapshot(), null, 2)], { type: "application/json" });
    const a = document.createElement("a");
    a.href = URL.createObjectURL(blob);
    a.download = `lvgl-design-${Date.now()}.json`;
    a.click();
    URL.revokeObjectURL(a.href);
  });
  document.addEventListener("keydown", (e) => {
    const tag = (e.target?.tagName || "").toLowerCase();
    if (tag === "textarea" || tag === "input" || tag === "select") return;
    if (e.key === "ArrowLeft" || e.key === "ArrowUp") { e.preventDefault(); rotate(-1); }
    else if (e.key === "ArrowRight" || e.key === "ArrowDown") { e.preventDefault(); rotate(1); }
    else if (e.key === "Enter" || e.key === " ") { e.preventDefault(); activateFocused(); }
    else if (e.key === "Escape" || e.key === "Backspace") { e.preventDefault(); goBack(); }
  });
  canvas.addEventListener("click", (e) => {
    const r = canvas.getBoundingClientRect();
    const x = ((e.clientX - r.left) / r.width) * W;
    const y = ((e.clientY - r.top) / r.height) * H;
    let hit = -1;
    state.nav.forEach((it, i) => {
      if (!it.rect) return;
      const b = it.rect;
      if (x >= b.x && y >= b.y && x <= b.x + b.w && y <= b.y + b.h) hit = i;
    });
    if (hit >= 0) {
      state.focus = hit;
      if (["listrow", "button", "switch"].includes(state.nav[hit].kind)) activateFocused();
      else render();
    }
  });
}

// ── 依 stage 大小等比縮放 canvas（WebMaster iframe 高度可能比 1000px 細）──
function fitCanvas() {
  const stage = $(".stage");
  if (!stage || !canvas) return;
  const maxW = Math.max(160, stage.clientWidth - 24);
  const maxH = Math.max(120, stage.clientHeight - 24);
  const s = Math.min(maxW / W, maxH / H);
  canvas.style.width = `${Math.floor(W * s)}px`;
  canvas.style.height = `${Math.floor(H * s)}px`;
}
window.addEventListener("resize", fitCanvas);

// ── 啟動 ───────────────────────────────────────────────────
async function loadAll() {
  const r = await fetch("/api/lvgl/design");
  const j = await r.json();
  if (!r.ok) throw new Error(j.detail || `HTTP ${r.status}`);
  state.design = j;
  state.pages = new Map(j.pages.map((p) => [p.id, p]));
  state.pageId = j.start || j.pages[0]?.id;
  state.themeMode = "light";
  state.history = [];
  state.focus = 0;
  fonts.zh = await loadBinFont("/api/lvgl/font?role=zh", "zh_hant_16");
  fonts.icon = await loadBinFont("/api/lvgl/font?role=icon", "icons_16");
  refreshPageSelect();
  $("#themeSel").value = state.themeMode;
  syncEditor();
  render();
  if (j.ui_dir) $("#toast") && toast(`設計來源：${j.ui_dir}`);
}
async function init() {
  try {
    await loadAll();
    bindUI();
    loadDesigns();
    pollConnection();
    setInterval(pollConnection, 4000);
    setInterval(() => {
      state.uptime++;
      const kb = heapBytes() / 1024;
      state.heapHist.push(kb);
      if (state.heapHist.length > 64) state.heapHist.shift();
      render();
    }, 1000);
  } catch (e) {
    document.body.innerHTML = `<pre style="color:#e2564a;padding:24px;white-space:pre-wrap">LVGL Studio 載入失敗：\n${e.stack || e.message}\n\n請確認由 WebMaster 的 /lvgl 開啟（需要 server API）。</pre>`;
  }
}
init();
