/* ESP WebMaster — Project 結構化設定（只寫 WebMaster ports 副本）
 *
 * 為什麼唔用 raw textarea 就算：tasks.json／network.json（WiFi）／hardware.json
 * （GPIO mapping）係最常改又最容易靜默寫錯嘅三份檔。呢度提供表單＋前端驗證；
 * 儲存仍然走既有 POST /api/build/catalog/project/file，server 會再對齊 firmware
 * parser 驗一次（project_config.py），唔合法直接 400。
 *
 * 跟 62-catalog.js 同一份資料來源：BuildApi.info() 的 board/project 選擇。
 * 只讀取／修改所選 project 的檔案；唔會碰主程式 ports/。
 */
"use strict";

const ProjectConfigUI = (function () {
  const PATHS = {
    tasks: "data/config/tasks.json",
    wifi: "data/config/network.json",
    hardware: "data/config/hardware.json",
  };
  const STANDARD_TASKS = [
    "render_task", "pixel_encode_task", "pixel_paint_task", "pixel_effect_task",
    "lvgl_task", "trigger_task", "schedule_task", "player_task",
    "player_read_task", "player_decode_task", "player_mix_task",
  ];
  const TASK_LEVELS = [
    ["", "（未寫＝firmware 預設）"],
    ["-2", "-2 · 唔編入 build"],
    ["-1", "-1 · runtime 唔啟動"],
    ["0", "0"], ["1", "1"], ["2", "2"], ["3", "3"],
    ["4", "4"], ["5", "5"], ["6", "6"], ["7", "7"],
  ];
  const AFF_OPTS = [
    ["", "（未寫＝[0,0]）"],
    ["0,0", "唔跑 [0,0]"],
    ["1,0", "core 0 [1,0]"],
    ["0,1", "core 1 [0,1]"],
  ];
  const HW_SECTIONS = ["ETH", "USB", "PIN", "SPI", "TFT", "I2C", "I80",
    "UART", "I2S", "PWM", "SDIO", "ENC", "XL9555", "RMT"];
  const HW_UNTYPED = ["I2S", "XL9555", "USB"];

  const S = {
    board: "",
    project: "",
    kind: "tasks",
    data: null,
    projectJson: null,
    hwFields: [],
    loadSeq: 0,
    flagSeq: 0,
  };

  function clone(v) {
    return JSON.parse(JSON.stringify(v === undefined ? null : v));
  }

  function setHint(sel, text, tone) {
    const el = $(sel);
    if (!el) return;
    el.textContent = text || "";
    el.style.color = tone === "err" ? "var(--danger)"
      : (tone === "warn" ? "var(--amber)" : (tone === "ok" ? "var(--success)" : ""));
  }

  function setState(text, tone) {
    const el = $("#structState");
    if (!el) return;
    el.textContent = text;
    el.className = "chip" + (tone ? " " + tone : "");
  }

  function truthyEnable(v) {
    return v === true || v === 1 || v === "1" || v === "true";
  }

  function selection() {
    const info = (typeof BuildApi !== "undefined") ? BuildApi.info() : null;
    const bs = $("#buildBoard");
    const ps = $("#buildProject");
    const board = bs ? bs.value : "";
    if (!info || !board) return { board: "", project: "" };
    const b = (info.boards || []).find((x) => x.name === board);
    if (!b) return { board: "", project: "" };
    const pslist = b.projects || [];
    let proj = ps ? ps.value : "";
    if (!proj || !pslist.some((p) => p.name === proj)) {
      const def = pslist.find((p) => p.default)
        || pslist.find((p) => p.name === b.name) || pslist[0];
      proj = def ? def.name : "";
    }
    return { board, project: proj };
  }

  function currentKind() {
    const sel = $("#structKind");
    const k = sel ? sel.value : "tasks";
    return PATHS[k] ? k : "tasks";
  }

  function tailText(path) {
    let s = "";
    for (let i = 1; i < path.length; i++) {
      const p = path[i];
      s += (typeof p === "number") ? ("[" + p + "]") : ((s ? "." : "") + p);
    }
    return s;
  }

  function setByPath(obj, path, value) {
    let cur = obj;
    for (let i = 0; i < path.length - 1; i++) {
      cur = cur[path[i]];
      if (cur === null || typeof cur !== "object") return;
    }
    cur[path[path.length - 1]] = value;
  }

  /* 同 project_config._walk_pins 同一套規則：GPIO object／scalar、RMT.gpio、
   * I80 list 的 data／wr／dc／cs。 */
  function walkPins(section, node, path, label, out) {
    if (Array.isArray(node)) {
      node.forEach((v, i) => walkPins(section, v, path.concat([i]), label, out));
      return;
    }
    if (!node || typeof node !== "object") return;
    const lbl = (typeof node.label === "string" && node.label) ? node.label : label;
    const has = (k) => Object.prototype.hasOwnProperty.call(node, k);
    if (has("GPIO")) {
      const gpio = node.GPIO;
      const base = path.concat(["GPIO"]);
      if (gpio && typeof gpio === "object" && !Array.isArray(gpio)) {
        for (const [k, v] of Object.entries(gpio)) {
          if (section === "ETH" && k === "spi") continue;   // SPI index，唔係 pin
          out.push({
            section, path: base.concat([k]),
            kind: Array.isArray(v) ? "list" : "scalar",
            value: v, itemLabel: lbl,
          });
        }
      } else if (gpio === null || typeof gpio === "number") {
        out.push({ section, path: base, kind: "scalar", value: gpio, itemLabel: lbl });
      }
    }
    if (has("gpio")) {
      out.push({ section, path: path.concat(["gpio"]), kind: "scalar",
        value: node.gpio, itemLabel: lbl });
    }
    if (section === "I80") {
      for (const k of ["data", "wr", "dc", "cs"]) {
        if (has(k)) {
          out.push({
            section, path: path.concat([k]),
            kind: k === "data" ? "list" : "scalar",
            value: node[k], itemLabel: lbl,
          });
        }
      }
    }
    const handled = new Set(["GPIO", "gpio", "label"]);
    if (section === "I80") ["data", "wr", "dc", "cs"].forEach((k) => handled.add(k));
    for (const [k, v] of Object.entries(node)) {
      if (handled.has(k) || k.startsWith("_")) continue;
      if (v && typeof v === "object") walkPins(section, v, path.concat([k]), lbl, out);
    }
  }

  function fieldLabel(f) {
    const tail = tailText(f.path);
    if (!f.itemLabel) return tail;
    const last = f.path[f.path.length - 1];
    return f.itemLabel + " · " + (typeof last === "string" ? last : tail);
  }

  function pinText(v) {
    if (v === null || v === undefined) return "";
    if (Array.isArray(v)) return v.join(", ");
    return String(v);
  }

  function pinHint(f) {
    const tail = tailText(f.path);
    if (f.kind === "list") {
      if (f.section === "SPI") return "GPIO array，逗號分隔（最多 8；空＝[]）";
      if (f.section === "SDIO") return "GPIO array，逗號分隔（最多 4；-1＝未用）";
      return "GPIO array，逗號分隔（-1＝未用；空＝[]）";
    }
    const strict = (f.section === "ETH" && tail.startsWith("GPIO."))
      || (f.section === "SDIO" && /^list\[\d+\]\.GPIO\.(sck|cmd)$/.test(tail));
    if (strict) return "-1＝未用；或 0..54（唔收 null）";
    if (f.value === null) return "null＝未接；填 0..54 啟用（唔好寫 -1）";
    return "-1＝未設定；null＝未接；或 0..54";
  }

  function showKind(kind) {
    for (const k of ["tasks", "wifi", "hardware"]) {
      const el = $(k === "tasks" ? "#structTasks" : (k === "wifi" ? "#structWifi" : "#structHw"));
      if (el) el.classList.toggle("hidden", k !== kind);
    }
    const sel = $("#structKind");
    if (sel && sel.value !== kind) sel.value = kind;
  }

  function clearUI(msg) {
    S.data = null;
    S.hwFields = [];
    $("#structTaskRows").innerHTML = "";
    $("#structHwSections").innerHTML = "";
    $("#structHwWarn").textContent = "";
    setState("未選擇", "amber");
    setHint("#structHint", msg || "先喺 Step 1 揀版型／Project。", "");
  }

  async function refreshProjectJson() {
    if (!S.board || !S.project) return;
    const seq = ++S.flagSeq;
    try {
      const r = await api("/api/build/catalog/project?board=" + encodeURIComponent(S.board)
        + "&project=" + encodeURIComponent(S.project));
      if (seq !== S.flagSeq || !r.data) return;
      S.projectJson = r.data.projectJson || {};
      updateWifiHint();
    } catch (_) { /* 唔阻表單；下次 loadKind 會再讀 */ }
  }

  async function refresh(force) {
    if (!$("#structKind")) return;
    const sel = selection();
    const changed = sel.board !== S.board || sel.project !== S.project;
    if (!changed && !force) {
      await refreshProjectJson();
      return;
    }
    S.board = sel.board;
    S.project = sel.project;
    S.projectJson = null;
    if (!sel.board || !sel.project) {
      clearUI();
      return;
    }
    await loadKind();
  }

  async function loadKind() {
    if (!S.board || !S.project) { clearUI(); return; }
    const kind = currentKind();
    S.kind = kind;
    const rel = PATHS[kind];
    const seq = ++S.loadSeq;
    showKind(kind);
    setState("讀取中…", "amber");
    setHint("#structHint", "讀取 " + rel + "…", "");
    try {
      const pr = await api("/api/build/catalog/project?board=" + encodeURIComponent(S.board)
        + "&project=" + encodeURIComponent(S.project));
      if (seq !== S.loadSeq) return;
      S.projectJson = (pr.data && pr.data.projectJson) || {};
      const fr = await api("/api/build/catalog/project/file?board=" + encodeURIComponent(S.board)
        + "&project=" + encodeURIComponent(S.project)
        + "&path=" + encodeURIComponent(rel));
      if (seq !== S.loadSeq) return;
      let parsed;
      try {
        parsed = JSON.parse((fr.data && fr.data.content) || "{}");
      } catch (e) {
        throw new Error("檔案唔係合法 JSON：" + e.message);
      }
      if (parsed === null || typeof parsed !== "object" || Array.isArray(parsed)) {
        throw new Error("JSON 根要係 object");
      }
      S.data = parsed;
      renderKind(kind, parsed);
      setState("已載入 " + rel, "led");
      setHint("#structHint", "已讀取 " + rel + "；改完按『儲存結構化設定』（server 會再驗證）。", "");
    } catch (e) {
      if (seq !== S.loadSeq) return;
      S.data = null;
      clearUI("讀取失敗：" + e.message);
      setState("讀取失敗", "err");
      setHint("#structHint", "讀取失敗：" + e.message, "err");
    }
  }

  function renderKind(kind, parsed) {
    showKind(kind);
    if (kind === "tasks") renderTasks(parsed);
    else if (kind === "wifi") renderWifi(parsed);
    else renderHw(parsed);
  }

  // ── tasks.json ───────────────────────────────────────────
  function addSelectOptions(sel, opts, want, invalidPrefix) {
    for (const [v, label] of opts) {
      const o = document.createElement("option");
      o.value = v;
      o.textContent = label;
      sel.appendChild(o);
    }
    let val = want === undefined ? "" : String(want);
    if (![...sel.options].some((o) => o.value === val)) {
      const o = document.createElement("option");
      o.value = val;
      o.textContent = (invalidPrefix || "（無效：%）").replace("%", val);
      sel.appendChild(o);
    }
    sel.value = val;
  }

  function renderTasks(data) {
    const rows = $("#structTaskRows");
    rows.innerHTML = "";
    const tasks = (data && Array.isArray(data.tasks)) ? data.tasks : [];
    if (!tasks.length) {
      const d = document.createElement("div");
      d.className = "small muted";
      d.textContent = "tasks.json 冇 tasks[] 條目 — 可以用『原始檔案』分頁編輯加入，或直接儲存空表。";
      rows.appendChild(d);
    }
    tasks.forEach((t, idx) => {
      const task = (t && typeof t === "object") ? t : {};
      const row = document.createElement("div");
      row.className = "struct-task-row";
      row.dataset.index = String(idx);

      const nm = document.createElement("span");
      nm.className = "mono";
      nm.textContent = task.name || "(冇名)";
      nm.title = task.name || "";
      row.appendChild(nm);

      const lv = document.createElement("select");
      lv.dataset.field = "level";
      lv.setAttribute("aria-label", "level " + (task.name || idx));
      addSelectOptions(lv, TASK_LEVELS,
        Object.prototype.hasOwnProperty.call(task, "level") ? task.level : "", "（無效 level：%）");
      row.appendChild(lv);

      const af = document.createElement("select");
      af.dataset.field = "affinity";
      af.setAttribute("aria-label", "affinity " + (task.name || idx));
      const afVal = Array.isArray(task.affinity) ? task.affinity.join(",") : "";
      addSelectOptions(af, AFF_OPTS,
        Object.prototype.hasOwnProperty.call(task, "affinity") ? afVal : "",
        "（無效 affinity：%）");
      row.appendChild(af);

      const pr = document.createElement("input");
      pr.type = "number";
      pr.min = "1";
      pr.max = "6";
      pr.step = "1";
      pr.placeholder = "def";
      pr.dataset.field = "prio";
      pr.setAttribute("aria-label", "prio " + (task.name || idx));
      pr.value = Object.prototype.hasOwnProperty.call(task, "prio") ? String(task.prio) : "";
      row.appendChild(pr);

      const wdWrap = document.createElement("label");
      wdWrap.className = "chip";
      const wd = document.createElement("input");
      wd.type = "checkbox";
      wd.dataset.field = "watchdog";
      wd.dataset.had = Object.prototype.hasOwnProperty.call(task, "watchdog") ? "1" : "0";
      wd.checked = task.watchdog === true;
      wdWrap.appendChild(wd);
      wdWrap.appendChild(document.createTextNode(" WDT"));
      row.appendChild(wdWrap);

      rows.appendChild(row);
    });
    const names = tasks.map((t) => (t && t.name) || "").filter(Boolean);
    const missing = STANDARD_TASKS.filter((n) => !names.includes(n));
    const extra = names.filter((n) => !STANDARD_TASKS.includes(n));
    let hint = "level=-2：project build gate（唔編入）；-1：已編入但 runtime 唔啟動；>=0：runtime 按 level／affinity 跑。"
      + "affinity 只可以 core0 或 core1（唔可以兩個一齊）。";
    if (missing.length) hint += " ⚠ 未列標準 task：" + missing.join("、");
    if (extra.length) hint += "（非標準 task：" + extra.join("、") + "）";
    const h = $("#structTasksHint");
    if (h) {
      h.textContent = hint;
      h.style.color = missing.length ? "var(--amber)" : "";
    }
  }

  function collectTasks() {
    const out = clone(S.data || {});
    if (!Array.isArray(out.tasks)) out.tasks = [];
    const errors = [];
    const rows = $$("#structTaskRows .struct-task-row");
    const seen = new Set();
    rows.forEach((row, idx) => {
      const t = out.tasks[idx];
      if (!t || typeof t !== "object") return;
      const name = typeof t.name === "string" ? t.name : "";
      const nm = name.trim();
      if (!nm || new TextEncoder().encode(name).length >= 24) {
        errors.push("tasks[" + idx + "].name 要係非空、少於 24 bytes");
      }
      if (seen.has(nm)) errors.push("task 名重複：" + nm);
      seen.add(nm);

      const lvEl = row.querySelector('[data-field="level"]');
      if (lvEl) {
        if (lvEl.value === "") delete t.level;
        else {
          const n = Number(lvEl.value);
          if (!Number.isInteger(n) || n < -2 || n > 7) {
            errors.push(t.name + "：level 要係 -2..7");
          } else t.level = n;
        }
      }
      const afEl = row.querySelector('[data-field="affinity"]');
      if (afEl) {
        if (afEl.value === "") delete t.affinity;
        else {
          const parts = afEl.value.split(",").map((x) => Number(x));
          if (parts.length !== 2 || parts.some((x) => x !== 0 && x !== 1) || (parts[0] === 1 && parts[1] === 1)) {
            errors.push(t.name + "：affinity 要係 [0,0]／[1,0]／[0,1]");
          } else t.affinity = parts;
        }
      }
      const prEl = row.querySelector('[data-field="prio"]');
      if (prEl) {
        const raw = prEl.value.trim();
        if (raw === "") delete t.prio;
        else {
          const n = Number(raw);
          if (!Number.isInteger(n) || n < 1 || n > 6) errors.push(t.name + "：prio 要係 1..6");
          else t.prio = n;
        }
      }
      const wdEl = row.querySelector('[data-field="watchdog"]');
      if (wdEl) {
        if (wdEl.checked || wdEl.dataset.had === "1") t.watchdog = !!wdEl.checked;
        else delete t.watchdog;
      }
    });
    return { data: out, errors };
  }

  // ── network.json（WiFi）──────────────────────────────────
  function updateWifiHint() {
    const el = $("#structWifiHint");
    if (!el) return;
    const buildOff = S.projectJson && S.projectJson.wifi === false;
    let text = "WiFi 有兩層閘：build-time 睇 project.json 的 wifi flag；runtime 睇 wifi.enable＋SSID。"
      + "enable 會寫數字 1／0（firmware UI 只讀 number）；AP ssid ≤31 bytes、密碼 1–7 bytes 會變開放熱點；"
      + "timeout_s 目前 firmware connect 未讀（硬編碼 15 s）。"
      + "credentials[]／其他 network 欄位保留原狀，要改請去『原始檔案』分頁。";
    if (buildOff) {
      text += " ⚠ 現時 project.json wifi=false：WiFi 未編入 firmware；就算 enable=1 都只會 off_compile。"
        + "要返 Step 2『功能開關』開 wifi flag 再 Build。";
    }
    el.textContent = text;
    el.style.color = buildOff ? "var(--amber)" : "";
  }

  function renderWifi(data) {
    const wifi = (data && data.wifi && typeof data.wifi === "object" && !Array.isArray(data.wifi))
      ? data.wifi : {};
    $("#structWifiEnable").checked = truthyEnable(wifi.enable);
    $("#structWifiMode").value = wifi.mode === "ap" ? "ap" : "sta";
    $("#structWifiSsid").value = typeof wifi.ssid === "string" ? wifi.ssid : "";
    $("#structWifiPw").value = typeof wifi.ssid_pw === "string" ? wifi.ssid_pw : "";
    $("#structWifiTimeout").value = (wifi.timeout_s !== undefined && wifi.timeout_s !== null)
      ? String(wifi.timeout_s) : "60";
    updateWifiHint();
  }

  function collectWifi() {
    const out = clone(S.data || {});
    if (!out.wifi || typeof out.wifi !== "object" || Array.isArray(out.wifi)) out.wifi = {};
    const wifi = out.wifi;
    const errors = [];
    const on = !!$("#structWifiEnable").checked;
    wifi.enable = on ? 1 : 0;      // firmware UI 只讀 number；bool true 會顯示關
    const mode = $("#structWifiMode").value;
    if (mode !== "sta" && mode !== "ap") errors.push('mode 只支援 "sta"／"ap"');
    else wifi.mode = mode;
    const ssid = $("#structWifiSsid").value;
    const pw = $("#structWifiPw").value;
    const ssidCap = mode === "ap" ? 31 : 32;
    const pwCap = mode === "ap" ? 63 : 64;
    if (new TextEncoder().encode(ssid).length > ssidCap) {
      errors.push("ssid 最多 " + ssidCap + " bytes" + (mode === "ap" ? "（AP）" : ""));
    }
    if (new TextEncoder().encode(pw).length > pwCap) {
      errors.push("ssid_pw 最多 " + pwCap + " bytes" + (mode === "ap" ? "（AP）" : ""));
    }
    wifi.ssid = ssid;
    wifi.ssid_pw = pw;
    const toRaw = $("#structWifiTimeout").value.trim();
    if (!/^\d+$/.test(toRaw) || Number(toRaw) < 1 || Number(toRaw) > 600) {
      errors.push("timeout_s 要係 1..600 整數");
    } else wifi.timeout_s = Number(toRaw);
    return { data: out, errors };
  }

  // ── hardware.json（GPIO mapping）──────────────────────────
  function renderHw(data) {
    const wrap = $("#structHwSections");
    wrap.innerHTML = "";
    S.hwFields = [];
    let any = false;
    for (const sec of HW_SECTIONS) {
      const o = data ? data[sec] : null;
      if (!o || typeof o !== "object" || Array.isArray(o)) continue;
      any = true;
      const secEl = document.createElement("div");
      secEl.className = "struct-hw-sec";
      const head = document.createElement("div");
      head.className = "struct-hw-head";
      const hasEnable = Object.prototype.hasOwnProperty.call(o, "enable");
      if (hasEnable) {
        const lbl = document.createElement("label");
        lbl.className = "chip";
        const cb = document.createElement("input");
        cb.type = "checkbox";
        cb.dataset.enableSec = sec;
        cb.checked = truthyEnable(o.enable);
        lbl.appendChild(cb);
        lbl.appendChild(document.createTextNode(" " + sec));
        head.appendChild(lbl);
      } else {
        const nm = document.createElement("span");
        nm.className = "sec-name";
        nm.textContent = sec;
        head.appendChild(nm);
      }
      if (HW_UNTYPED.includes(sec)) {
        const chip = document.createElement("span");
        chip.className = "chip amber";
        chip.textContent = "未型別化 → enable=1 會被忽略";
        head.appendChild(chip);
      }
      secEl.appendChild(head);

      const fields = [];
      walkPins(sec, o, [sec], null, fields);
      if (fields.length) {
        const grid = document.createElement("div");
        grid.className = "struct-pin-grid";
        for (const f of fields) {
          const idx = S.hwFields.length;
          S.hwFields.push(f);
          const cell = document.createElement("div");
          cell.className = "struct-pin";
          const lab = document.createElement("label");
          lab.textContent = fieldLabel(f);
          lab.title = fieldLabel(f);
          const inp = document.createElement("input");
          inp.type = "text";
          inp.value = pinText(f.value);
          inp.placeholder = pinHint(f);
          inp.title = pinHint(f);
          inp.dataset.pinIdx = String(idx);
          inp.spellcheck = false;
          inp.autocomplete = "off";
          inp.setAttribute("aria-label", sec + " " + fieldLabel(f));
          cell.appendChild(lab);
          cell.appendChild(inp);
          grid.appendChild(cell);
        }
        secEl.appendChild(grid);
      }
      wrap.appendChild(secEl);
    }
    if (!any) {
      const d = document.createElement("div");
      d.className = "small muted";
      d.textContent = "hardware.json 未有可結構化編輯的段 — 去『原始檔案』分頁編輯。";
      wrap.appendChild(d);
    }
    updateHwWarn();
  }

  function hwWarningsFromDom() {
    const warns = [];
    if (!S.data) return warns;
    for (const sec of HW_UNTYPED) {
      const o = S.data[sec];
      if (!o || typeof o !== "object" || Array.isArray(o)) continue;
      const cb = document.querySelector('#structHwSections input[data-enable-sec="' + sec + '"]');
      const on = cb ? cb.checked : truthyEnable(o.enable);
      if (on) warns.push(sec + " 段 firmware 未型別化／未有 driver：enable=1 會被忽略（只作紀錄）");
    }
    const active = {};
    const add = (pin, where) => {
      if (!Number.isInteger(pin) || pin < 0) return;
      (active[pin] = active[pin] || []).push(where);
    };
    for (const sec of HW_SECTIONS) {
      const o = S.data[sec];
      if (!o || typeof o !== "object" || Array.isArray(o)) continue;
      const cb = document.querySelector('#structHwSections input[data-enable-sec="' + sec + '"]');
      const on = cb ? cb.checked : truthyEnable(o.enable);
      if (!on) continue;
      const fields = [];
      walkPins(sec, o, [sec], null, fields);
      for (const f of fields) {
        const tail = tailText(f.path);
        if (Array.isArray(f.value)) {
          f.value.forEach((v, i) => add(v, tail + "[" + i + "]"));
        } else add(f.value, tail);
      }
    }
    for (const [pin, wh] of Object.entries(active)) {
      if (wh.length > 1) {
        warns.push("GPIO" + pin + " 同時出現喺 " + wh.join("、") + "（firmware claim 可能衝突；請自行核對）");
      }
    }
    return warns;
  }

  function updateHwWarn() {
    const el = $("#structHwWarn");
    if (!el) return;
    const warns = hwWarningsFromDom();
    el.textContent = warns.length ? "⚠ " + warns.join("；") : "";
    el.style.color = warns.length ? "var(--amber)" : "";
  }

  function collectHw() {
    const out = clone(S.data || {});
    const errors = [];
    document.querySelectorAll("#structHwSections input[data-enable-sec]").forEach((cb) => {
      const sec = cb.dataset.enableSec;
      const o = out[sec];
      if (!o || typeof o !== "object") return;
      const orig = o.enable;
      o.enable = (typeof orig === "boolean") ? !!cb.checked : (cb.checked ? 1 : 0);
    });
    document.querySelectorAll("#structHwSections input[data-pin-idx]").forEach((inp) => {
      inp.classList.remove("invalid");
      const f = S.hwFields[Number(inp.dataset.pinIdx)];
      if (!f) return;
      const raw = inp.value.trim();
      const tail = tailText(f.path);
      let value;
      let ok = true;
      if (f.kind === "list") {
        if (raw === "") value = [];
        else {
          const nums = [];
          for (const part of raw.split(/[\s,]+/).filter(Boolean)) {
            if (!/^-?\d+$/.test(part)) {
              errors.push(tail + " 要係整數（逗號分隔）");
              ok = false;
              break;
            }
            nums.push(Number(part));
          }
          const allowNeg = (f.section === "I80" && tail.endsWith(".data"))
            || (f.section === "SDIO" && tail.endsWith(".GPIO.data"));
          const lo = allowNeg ? -1 : 0;
          if (ok && nums.some((n) => n < lo || n > 54)) {
            errors.push(tail + " 要係 " + lo + "..54 整數");
            ok = false;
          }
          if (ok && f.section === "SPI" && nums.length > 8) {
            errors.push(tail + " 最多 8 條");
            ok = false;
          }
          if (ok && f.section === "SDIO" && nums.length > 4) {
            errors.push(tail + " 最多 4 條");
            ok = false;
          }
          value = nums;
        }
      } else {
        const strict = (f.section === "ETH" && tail.startsWith("GPIO."))
          || (f.section === "SDIO" && /^list\[\d+\]\.GPIO\.(sck|cmd)$/.test(tail));
        if (raw === "" || raw.toLowerCase() === "null") {
          if (strict) {
            errors.push(tail + " 唔可以 null（firmware 用 get_int；未用要寫 -1）");
            ok = false;
          } else value = null;
        } else if (!/^-?\d+$/.test(raw)) {
          errors.push(tail + " 要係整數（-1..54）或 null");
          ok = false;
        } else {
          const n = Number(raw);
          if (n < -1 || n > 54) {
            errors.push(tail + " 要係 -1..54 整數");
            ok = false;
          } else if (f.value === null && n === -1) {
            errors.push(tail + " 原本用 null 表示未接；要停用請保留 null（寫 -1 可能變 Pin(-1)）");
            ok = false;
          } else value = n;
        }
      }
      if (!ok) inp.classList.add("invalid");
      else setByPath(out, f.path, value);
    });
    return { data: out, errors };
  }

  // ── save（統一經既有 project/file API；server 會再驗）─────
  async function saveStructured() {
    if (!S.board || !S.project || !S.data) {
      setHint("#structHint", "未載入 project 設定", "err");
      return;
    }
    let res;
    if (S.kind === "tasks") res = collectTasks();
    else if (S.kind === "wifi") res = collectWifi();
    else res = collectHw();
    if (res.errors.length) {
      setState("驗證失敗", "err");
      setHint("#structHint", "驗證失敗：" + res.errors.join("；"), "err");
      toast("結構化設定驗證失敗：" + res.errors[0], "err", 8000);
      return;
    }
    const rel = PATHS[S.kind];
    const content = JSON.stringify(res.data, null, 2) + "\n";
    setState("儲存中…", "amber");
    setHint("#structHint", "儲存 " + rel + "…", "");
    try {
      const r = await api("/api/build/catalog/project/file", {
        method: "POST",
        headers: { "Content-Type": "application/json" },
        body: JSON.stringify({
          board: S.board, project: S.project, path: rel, content,
        }),
      });
      const warns = (r.data && r.data.warnings) || [];
      const fsel = $("#projFileSelect");
      if (fsel && fsel.value === rel) $("#projFileContent").value = content;
      toast("已儲存 " + rel + "（WebMaster 副本）", "ok", 5000);
      logLine("CATALOG 結構化儲存：" + S.project + " / " + rel
        + (warns.length ? "（" + warns.length + " 個提醒）" : ""), "info");
      await BuildApi.loadInfo(true);
      await loadKind();
      if (warns.length) {
        setState("已儲存（有提醒）", "amber");
        setHint("#structHint", "已儲存 " + rel + "；提醒：" + warns.join("；"), "warn");
      } else {
        setState("已儲存", "led");
        setHint("#structHint", "已儲存 " + rel + "；再按 Step 3 Build 才會入 firmware。", "ok");
      }
    } catch (e) {
      setState("儲存失敗", "err");
      setHint("#structHint", "儲存失敗：" + e.message, "err");
      toast("儲存結構化設定失敗：" + e.message, "err", 9000);
    }
  }

  function bind() {
    if (!$("#structKind")) return;
    document.addEventListener("espwm:build-selection", () => { refresh(false); });
    document.addEventListener("espwm:build-info", () => { refresh(false); });
    document.addEventListener("espwm:catalog-synced", () => { refresh(true); });
    document.addEventListener("espwm:project-file-saved", (e) => {
      const p = (e.detail && e.detail.path) || "";
      if (p === PATHS[S.kind] && S.board && S.project) loadKind();
    });
    const ksel = $("#structKind");
    if (ksel) ksel.onchange = () => {
      const sel = selection();
      if (sel.board !== S.board || sel.project !== S.project) refresh(true);
      else loadKind();
    };
    const save = $("#btnStructSave");
    if (save) save.onclick = () => { saveStructured(); };
    const wifiEn = $("#structWifiEnable");
    if (wifiEn) wifiEn.addEventListener("change", updateWifiHint);
    const hwWrap = $("#structHwSections");
    if (hwWrap) {
      hwWrap.addEventListener("change", (e) => {
        if (e.target && e.target.dataset && e.target.dataset.enableSec) updateHwWarn();
      });
    }
    refresh(true);
  }

  document.addEventListener("DOMContentLoaded", () => setTimeout(bind, 0));

  return { refresh, loadKind, saveStructured };
})();
