/* ESP WebMaster — 指令頁：模式手動設定（0x3105 MODE_SET／0x3106 MODE_STOP）
 *
 * 權威欄位（mp_Net-Core/slave/schema/pixel.json）：
 *   0x3105 MODE_SET  : mode_type u8 · mode_id u8 · start_delay_ms u16(LE) · brightness u8
 *                      brightness 0–254、255＝不改；協議明定**冇回覆**（睇燈）。
 *   0x3106 MODE_STOP : action u8（0＝暫停／保留模式狀態、1＝全關）；冇回覆。
 *   0x3101 MODE_LIST_QUERY : mode_type u8 → 0x3102：type u8 · count u8 · entries u16(LE) ×N
 *   0x3107 MODE_DETAIL_QUERY : type u8 · id u8 → 0x3108：type u8 · id u8 · total_ms u32 · name(str_u16len)
 *   0x3103 MODE_GET    → 0x3104：type u8 · id u8 · elapsed_ms u32 · total_ms u32 · running u8
 *
 * 廣播查詢（0x3101／0x3103／0x3107）firmware 預設 DROP，所以讀取一律單播。
 * 0x3105／0x3106 支援廣播（ADDR=0xFFFF），用 /api/cmd 的 addr／no_ack。
 */
"use strict";

const ModeManual = (function () {
  const MM_BCAST = 0xFFFF;

  const $id = (s) => document.getElementById(s);
  const hex8 = (v) => (Number(v) & 0xFF).toString(16).padStart(2, "0");
  const u16le = (v) => {
    const n = Number(v) & 0xFFFF;
    return hex8(n & 0xFF) + hex8(n >> 8);
  };

  function addrValue() {
    const el = $id("mmAddr");
    return el && el.value === "ff" ? MM_BCAST : null;
  }

  function typeValue() {
    return Number($id("mmType").value) || 1;
  }

  function numField(id, min, max, dflt) {
    const el = $id(id);
    let v = parseInt(el.value, 10);
    if (!Number.isFinite(v)) { v = dflt; }
    v = Math.max(min, Math.min(max, v));
    el.value = String(v);
    return v;
  }

  function show(text) {
    $id("mmResult").textContent = text;
  }

  async function cmd(cmdHex, payloadHex, opts) {
    const o = opts || {};
    const body = {
      cmd: cmdHex,
      payload_hex: payloadHex || "",
      timeout: o.timeout == null ? 4 : o.timeout,
    };
    if (o.expect && o.expect.length) { body.expect = o.expect; }
    if (o.addr != null) { body.addr = o.addr; }
    if (o.noAck) { body.no_ack = true; }
    return api("/api/cmd", {
      method: "POST",
      headers: { "Content-Type": "application/json" },
      body: JSON.stringify(body),
    });
  }

  function parseRspOk(j) {
    if (!j || !j.hex) { throw new Error("冇回覆"); }
    return hexToBytes(j.hex);
  }

  function fmtMs(ms) {
    const v = Number(ms);
    if (!Number.isFinite(v) || v <= 0) { return "?"; }
    return (v / 1000).toFixed(v % 1000 === 0 ? 0 : 1) + " s";
  }

  // ── 讀清單（單播）：0x3101 → 0x3102，再逐個 0x3107 攞名／長度 ──
  async function loadList() {
    const t = typeValue();
    const btn = $id("mmLoadList");
    const sel = $id("mmList");
    btn.disabled = true;
    $id("mmListInfo").textContent = "讀取中…";
    try {
      const r = await cmd("0x3101", hex8(t), { expect: ["0x3102"], timeout: 4 });
      const b = parseRspOk(r);
      if (b.length < 2) { throw new Error("0x3102 太短"); }
      const cnt = b[1];
      const ids = [];
      for (let i = 0; i < cnt && 2 + 2 * i + 1 < b.length; i++) {
        ids.push(b[2 + 2 * i] | (b[3 + 2 * i] << 8));
      }
      // 逐個查名（有回覆先有 name；冇回覆就只顯示 id）
      const names = {};
      for (const raw of ids) {
        const mt = (raw >> 8) & 0xFF;
        const mid = raw & 0xFF;
        try {
          const d = await cmd("0x3107", hex8(mt || t) + hex8(mid),
                              { expect: ["0x3108"], timeout: 2 });
          const db = parseRspOk(d);
          if (db.length >= 7) {
            const total = (db[2] | (db[3] << 8) | (db[4] << 16) | (db[5] << 24)) >>> 0;
            const nlen = db[6] | (db[7] << 8);
            const name = new TextDecoder().decode(db.slice(8, 8 + nlen));
            names[mid] = { name: name, total: total };
          }
        } catch (_) { /* 個別 mode 查唔到名唔緊要 */ }
      }
      sel.innerHTML = "";
      for (const raw of ids) {
        const mt = (raw >> 8) & 0xFF;
        const mid = raw & 0xFF;
        const info = names[mid];
        const o = document.createElement("option");
        o.value = String(raw);
        o.dataset.type = String(mt || t);
        o.dataset.id = String(mid);
        const label = info && info.name ? info.name : "mode " + mid;
        o.textContent = label + "（id " + mid + (mt ? " · type " + mt : "") +
          (info && info.total ? " · " + fmtMs(info.total) : "") + "）";
        sel.appendChild(o);
      }
      $id("mmListInfo").textContent = cnt + " 個（type " + t + "）";
      if (ids.length) { applyEntry(sel.value); }
      show("0x3102：" + cnt + " 個模式\n" + ids.map((x) => "0x" + x.toString(16).padStart(4, "0")).join(", "));
    } catch (e) {
      $id("mmListInfo").textContent = "讀取失敗";
      show("讀清單失敗：" + e.message + "\n（0x3101／0x3107 要單播；廣播查詢 firmware 會 DROP）");
    } finally {
      btn.disabled = false;
    }
  }

  function applyEntry(raw) {
    const sel = $id("mmList");
    const opt = sel.options[sel.selectedIndex];
    if (!opt || !opt.dataset.id) { return; }
    $id("mmId").value = opt.dataset.id;
    if (opt.dataset.type) { $id("mmType").value = opt.dataset.type; }
  }

  // ── 0x3105：播放燈效（冇回覆）──
  async function play() {
    const mt = typeValue();
    const mid = numField("mmId", 0, 255, 1);
    const delay = numField("mmDelay", 0, 65535, 0);
    const bright = numField("mmBright", 0, 255, 255);
    const payload = hex8(mt) + hex8(mid) + u16le(delay) + hex8(bright);
    const addr = addrValue();
    try {
      await cmd("0x3105", payload, { addr: addr, noAck: true });
      const where = addr === MM_BCAST ? "廣播 0xFFFF" : "目前裝置（單播）";
      show("已送出 0x3105（無回覆，睇燈）\n" +
        "目標：" + where + "\n" +
        "payload：" + payload + "\n" +
        "  mode_type=" + mt + "  mode_id=" + mid +
        "  start_delay_ms=" + delay + "  brightness=" + bright +
        (bright === 255 ? "（不改）" : ""));
      logLine("MODE_SET 0x3105 → " + where + "  payload " + payload, "ok");
    } catch (e) {
      show("送出失敗：" + e.message);
    }
  }

  // ── 0x3106：暫停（0）／全關（1）（冇回覆）──
  async function stop(action) {
    const addr = addrValue();
    try {
      await cmd("0x3106", hex8(action), { addr: addr, noAck: true });
      const where = addr === MM_BCAST ? "廣播 0xFFFF" : "目前裝置（單播）";
      show("已送出 0x3106 action=" + action + "（" +
        (action === 0 ? "暫停／保留模式狀態" : "全關／清燈") + "，無回覆）\n目標：" + where);
      logLine("MODE_STOP 0x3106 action=" + action + " → " + where, "ok");
    } catch (e) {
      show("送出失敗：" + e.message);
    }
  }

  // ── 0x3103：查播放狀態（單播，0x3104）──
  async function getState() {
    try {
      const r = await cmd("0x3103", "", { expect: ["0x3104"], timeout: 3 });
      const b = parseRspOk(r);
      const mt = b[0], mid = b[1];
      const elapsed = (b[2] | (b[3] << 8) | (b[4] << 16) | (b[5] << 24)) >>> 0;
      const total = (b[6] | (b[7] << 8) | (b[8] << 16) | (b[9] << 24)) >>> 0;
      const running = b[10];
      show("0x3104 播放狀態\n" +
        "mode_type=" + mt + "  mode_id=" + mid +
        "  running=" + running + "（" + (running ? "播放中" : "停止／未播放") + "）\n" +
        "elapsed_ms=" + elapsed + "（" + fmtMs(elapsed) + "）\n" +
        "total_ms=" + total + "（" + fmtMs(total) + "）");
    } catch (e) {
      show("查狀態失敗：" + e.message +
        "\n（display-only build 可能冇 0x3103 handler，0x3104 唔會返）");
    }
  }

  function init() {
    if (!$id("mmPlay")) { return; }   // 唔喺指令頁
    $id("mmLoadList").addEventListener("click", loadList);
    $id("mmList").addEventListener("change", () => applyEntry($id("mmList").value));
    $id("mmPlay").addEventListener("click", play);
    $id("mmPause").addEventListener("click", () => stop(0));
    $id("mmStopAll").addEventListener("click", () => stop(1));
    $id("mmGet").addEventListener("click", getState);
    // 記住上次用嘅值
    try {
      const saved = JSON.parse(localStorage.getItem("espwm_mode_manual") || "{}");
      if (saved.type) { $id("mmType").value = String(saved.type); }
      if (saved.id != null) { $id("mmId").value = String(saved.id); }
      if (saved.delay != null) { $id("mmDelay").value = String(saved.delay); }
      if (saved.bright != null) { $id("mmBright").value = String(saved.bright); }
      if (saved.addr) { $id("mmAddr").value = saved.addr; }
    } catch (_) { /* ignore */ }
    const save = () => {
      try {
        localStorage.setItem("espwm_mode_manual", JSON.stringify({
          type: $id("mmType").value, id: $id("mmId").value,
          delay: $id("mmDelay").value, bright: $id("mmBright").value,
          addr: $id("mmAddr").value,
        }));
      } catch (_) { /* ignore */ }
    };
    ["mmType", "mmId", "mmDelay", "mmBright", "mmAddr"].forEach((k) => {
      $id(k).addEventListener("change", save);
    });
  }

  return { init: init };
})();

if (document.readyState === "loading") {
  document.addEventListener("DOMContentLoaded", () => ModeManual.init());
} else {
  ModeManual.init();
}
