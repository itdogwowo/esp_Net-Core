/* ESP WebMaster — 固件頁引導流程（Step 0：燒錄（預設）／建立固件；燒錄方法 tab）
 *
 * 原則：唔複製原有邏輯，只控制現有 cards 的顯示，重用 60-flash.js／61-build.js／
 * 62-catalog.js／65-browser-flash.js 同所有既有 ids。所有燒錄按鈕同 server 流程不變。
 * 燒錄來源：
 *   1) 板＋project 的已 build 映像（GET /api/build/artifacts → /api/build/artifact）
 *   2) 自己上傳 .bin（原本 #fwPicker／#fwDrop）→ state.fwFile ＋ state.espFile
 * 燒錄方法：NC4 OTA（預設）／Server ESPTOOL／Web Serial 頁面燒錄。
 */
"use strict";

const FlowUI = (function () {
  const S = { mode: "flash", method: "ota", info: null, items: [], seq: 0, flagSeq: 0 };

  const MODE_META = {
    flash: {
      label: "燒錄",
      hint: "而家係「燒錄」：1 揀來源 → 2 揀方法 → 開始燒錄。想改／建立 firmware 就揀「建立固件」。",
    },
    build: {
      label: "建立固件",
      hint: "而家係「建立固件」：Step 1 揀版型／Project → Step 2 改設定 → Step 3 Build；建置完成會自動帶去「燒錄」並預選新映像。",
    },
  };
  const METHOD_META = {
    ota: {
      label: "NC4 OTA",
      hint: "NC4 OTA 唔使 download mode；S3 日常用呢個。燒錄期間唔好拔線。",
    },
    esptool: {
      label: "Server ESPTOOL",
      hint: "由 server 暫放序列埠再燒；P4 USJ／ROM 模式，或者已入 download mode 嘅板先用。",
    },
    browser: {
      label: "頁面燒錄（Web Serial）",
      hint: "喺瀏覽器直接燒，唔經 server esptool。次序：交出序列埠 → 揀埠燒錄 → 交還序列埠。",
    },
  };

  function setChip(sel, text, tone) {
    const el = $(sel);
    if (!el) return;
    el.textContent = text;
    el.className = "chip" + (tone ? " " + tone : "");
  }

  function buildInfo() {
    return (typeof BuildApi !== "undefined") ? BuildApi.info() : null;
  }

  function boardOf(name) {
    return (((S.info || {}).boards) || []).find((b) => b.name === name) || null;
  }

  function setMode(mode) {
    if (!MODE_META[mode]) mode = "flash";
    S.mode = mode;
    document.querySelectorAll("#flashModeCard .flow-mode-btn").forEach((btn) => {
      const on = btn.dataset.flowMode === mode;
      btn.classList.toggle("active", on);
      btn.setAttribute("aria-pressed", on ? "true" : "false");
    });
    const fb = $("#flowFlash");
    const bb = $("#flowBuild");
    if (fb) fb.classList.toggle("hidden", mode !== "flash");
    if (bb) bb.classList.toggle("hidden", mode !== "build");
    setChip("#flowModeState", MODE_META[mode].label, "led");
    const hint = $("#flowModeHint");
    if (hint) hint.textContent = MODE_META[mode].hint;
    if (mode === "flash") {
      if (!S.info) syncFromBuildInfo();
      else refreshFlashArtifacts();
    }
  }

  function setMethod(method) {
    if (!METHOD_META[method]) method = "ota";
    S.method = method;
    document.querySelectorAll(".flash-method").forEach((el) => {
      el.classList.toggle("hidden", el.dataset.flashMethod !== method);
    });
    document.querySelectorAll("#flashMethodCard button[data-flash-method]").forEach((btn) => {
      const on = btn.dataset.flashMethod === method;
      btn.classList.toggle("active", on);
      // 綠色 highlight 本身係 .btn.primary；唔拖住 primary 就會一直留喺 OTA 度。
      btn.classList.toggle("primary", on);
      btn.setAttribute("aria-pressed", on ? "true" : "false");
    });
    setChip("#flashMethodState", METHOD_META[method].label, "");
    const hint = $("#flashMethodHint");
    if (hint) hint.textContent = METHOD_META[method].hint;
  }

  function fillFlashProjects() {
    const psel = $("#flashProject");
    const bsel = $("#flashBoard");
    if (!psel || !bsel) return;
    const prev = psel.value;
    psel.innerHTML = "";
    const auto = document.createElement("option");
    auto.value = "";
    auto.textContent = "（default project）";
    psel.appendChild(auto);
    const b = boardOf(bsel.value);
    ((b && b.projects) || []).forEach((p) => {
      const o = document.createElement("option");
      o.value = p.name;
      o.textContent = p.name + (p.default ? "（default）" : "");
      psel.appendChild(o);
    });
    if (prev && [...psel.options].some((o) => o.value === prev)) psel.value = prev;
  }

  function populateFlashBoards() {
    const bsel = $("#flashBoard");
    if (!bsel) return;
    const prev = bsel.value;
    const boards = ((S.info || {}).boards) || [];
    bsel.innerHTML = "";
    boards.forEach((b) => {
      const o = document.createElement("option");
      o.value = b.name;
      o.textContent = b.name + (b.chip ? "  [" + b.chip + "]" : "");
      bsel.appendChild(o);
    });
    let pick = prev;
    if (!pick || !boards.some((b) => b.name === pick)) {
      const buildSel = $("#buildBoard");
      const buildVal = buildSel ? buildSel.value : "";
      if (buildVal && boards.some((b) => b.name === buildVal)) pick = buildVal;
      else {
        const prefer = boards.find((b) => /S3-Matrix/.test(b.name)) || boards[0];
        pick = prefer ? prefer.name : "";
      }
    }
    if (pick) bsel.value = pick;
    fillFlashProjects();
  }

  function syncFromBuildInfo() {
    S.info = buildInfo();
    if (!S.info) return;
    populateFlashBoards();
    refreshFlashArtifacts();
    refreshProjectFlags();
  }

  function setSourceHint(text, tone) {
    const el = $("#flashSourceHint");
    if (!el) return;
    el.textContent = text;
    el.style.color = tone === "err" ? "var(--danger)" : (tone === "ok" ? "var(--success)" : "");
  }

  function markUploadedFile(file) {
    if (!file) return;
    setChip("#flashSourceState", "已揀上傳 .bin", "led");
    setSourceHint(file.name + " · " + fmtBytes(file.size), "ok");
  }

  function setFlagChip(sel, on, offText, onText) {
    const el = $(sel);
    if (!el) return;
    el.textContent = on ? onText : offText;
    el.className = "chip" + (on ? " led" : "");
  }

  /* 燒錄來源卡顯示所選 project 的 compile 開關（project.json）。
   * 只讀：真正改 flag 要喺「建立固件」的 Project 細節設定；燒錄頁只需要一眼知
   * 呢個 project 有冇編入 LVGL(TFT)／WiFi／pixel。 */
  async function refreshProjectFlags() {
    const bsel = $("#flashBoard");
    const psel = $("#flashProject");
    const hint = $("#flashFlagsHint");
    const reset = () => {
      setFlagChip("#flashFlagTft", false, "TFT —", "");
      setFlagChip("#flashFlagLvgl", false, "LVGL —", "");
      setFlagChip("#flashFlagPlayer", false, "player —", "");
      setFlagChip("#flashFlagWifi", false, "WiFi —", "");
      setFlagChip("#flashFlagPixel", false, "pixel —", "");
    };
    if (!bsel || !bsel.value || !S.info) {
      reset();
      if (hint) hint.textContent = "";
      return;
    }
    const seq = ++S.flagSeq;
    try {
      const r = await api("/api/build/catalog/project?board=" + encodeURIComponent(bsel.value)
        + "&project=" + encodeURIComponent(psel ? psel.value : ""));
      if (seq !== S.flagSeq) return;
      const pj = (r.data && r.data.projectJson) || {};
      const legacy = (typeof pj.tft !== "boolean" && typeof pj.lvgl !== "boolean"
        && typeof pj.display === "boolean") ? pj.display : false;
      const tft = typeof pj.tft === "boolean" ? pj.tft : legacy;
      const lvgl = typeof pj.lvgl === "boolean" ? pj.lvgl : legacy;
      setFlagChip("#flashFlagTft", !!tft, "TFT 關", "TFT 開");
      setFlagChip("#flashFlagLvgl", !!lvgl, "LVGL 關", "LVGL 開");
      setFlagChip("#flashFlagPlayer", !!pj.player, "player 關", "player 開");
      setFlagChip("#flashFlagWifi", !!pj.wifi, "WiFi 關", "WiFi 開");
      setFlagChip("#flashFlagPixel", !!pj.pixel, "pixel 關", "pixel 開");
      if (hint) hint.textContent = "只讀；依 WebMaster 副本 project.json（tft／lvgl／player／wifi／pixel；改 flag 再 Build 去「建立固件」）。";
    } catch (e) {
      if (seq !== S.flagSeq) return;
      reset();
      if (hint) hint.textContent = "讀 project.json 失敗：" + e.message;
    }
  }

  async function refreshFlashArtifacts() {
    const boardSel = $("#flashBoard");
    const projSel = $("#flashProject");
    const sel = $("#flashArtifactSelect");
    const use = $("#btnFlashUseArtifact");
    if (!boardSel || !sel || !use) return;
    const board = boardSel.value;
    const project = projSel ? projSel.value : "";
    const seq = ++S.seq;
    S.items = [];
    if (!board || !S.info) {
      sel.innerHTML = "";
      sel.disabled = true;
      use.disabled = true;
      setSourceHint("未有 board 清單 — 先載入 build info", "");
      return;
    }
    sel.disabled = true;
    use.disabled = true;
    setSourceHint("讀取已 build 映像中…", "");
    try {
      const r = await api("/api/build/artifacts?board=" + encodeURIComponent(board)
        + "&project=" + encodeURIComponent(project));
      if (seq !== S.seq) return;
      const items = (r.data && r.data.items) || [];
      S.items = items;
      sel.innerHTML = "";
      if (!items.length) {
        const o = document.createElement("option");
        o.value = "";
        o.textContent = "（未有已 build 映像）";
        sel.appendChild(o);
        sel.disabled = true;
        use.disabled = true;
        setSourceHint("未搵到 WebMaster build 過嘅映像 — 可以用下面自己上傳 .bin，或者去「建立固件」。", "");
        return;
      }
      items.forEach((it, i) => {
        const o = document.createElement("option");
        o.value = String(i);
        const when = (it.builtAt || "").replace("T", " ").slice(0, 16);
        o.textContent = (it.latest ? "最新 · " : "") + it.name
          + " · " + fmtBytes(it.size || 0) + (when ? " · " + when : "");
        sel.appendChild(o);
      });
      sel.disabled = false;
      use.disabled = false;
      setSourceHint("搵到 " + items.length + " 個 WebMaster 映像；最新：" + items[0].name, "");
    } catch (e) {
      if (seq !== S.seq) return;
      sel.innerHTML = "";
      sel.disabled = true;
      use.disabled = true;
      setSourceHint("讀映像清單失敗：" + e.message, "err");
    }
  }

  async function useFlashArtifact() {
    const sel = $("#flashArtifactSelect");
    const use = $("#btnFlashUseArtifact");
    if (!sel) return;
    const it = S.items[Number(sel.value)];
    if (!it) {
      toast("先揀一個已 build 映像", "warn", 4000);
      return;
    }
    use.disabled = true;
    setChip("#flashSourceState", "載入中…", "amber");
    try {
      const r = await api("/api/build/artifact?path=" + encodeURIComponent(it.path));
      const blob = await r.blob();
      const file = new File([blob], it.name, { type: "application/octet-stream" });
      pickFirmware(file);
      pickEspFile(file);
      state.artifactPath = it.path || "";
      state.artifactFull = !!it.full;
      syncFullUpdateButton();
      setChip("#flashSourceState", "已揀映像", "led");
      setSourceHint("已載入 " + it.name + "（" + fmtBytes(it.size || blob.size) + "）— 再揀方法同開始燒錄。", "ok");
      toast("已載入映像：" + it.name, "ok", 4000);
      logLine("FLOW 用已 build 映像：" + it.name, "info");
    } catch (e) {
      setChip("#flashSourceState", "載入失敗", "err");
      setSourceHint("載入映像失敗：" + e.message, "err");
      toast("載入映像失敗：" + e.message, "err", 8000);
    } finally {
      use.disabled = false;
    }
  }

  /* Build 成功（61-build.js dispatch espwm:build-done）→ 自動切去燒錄 flow，
   * 揀返同一個 board/project，並預選、載入剛 build 出的映像。 */
  async function onBuildDone(result) {
    if (!result || !result.ok || !result.artifact) return;
    const bsel = $("#flashBoard");
    const psel = $("#flashProject");
    if (!bsel || !psel) return;
    if (S.info && [...bsel.options].some((o) => o.value === result.board)) {
      bsel.value = result.board;
    }
    fillFlashProjects();
    const want = result.project || "";
    if ([...psel.options].some((o) => o.value === want)) psel.value = want;
    setMode("flash");
    await Promise.all([refreshFlashArtifacts(), refreshProjectFlags()]);
    const idx = S.items.findIndex((it) => it.path === result.artifact);
    const sel = $("#flashArtifactSelect");
    if (idx >= 0 && sel) {
      sel.value = String(idx);
      await useFlashArtifact();
      setSourceHint("Build 完成 → 已帶到燒錄並預選 " + S.items[idx].name + "；再揀方法開始燒錄。", "ok");
      logLine("FLOW Build 完成 → 已帶到燒錄：" + S.items[idx].name, "info");
    } else {
      setSourceHint("Build 完成，但映像清單搵唔到 " + result.artifact + "；可手動揀映像或上傳。", "err");
    }
  }

  function bind() {
    if (!$("#flashModeCard")) return;
    document.querySelectorAll("#flashModeCard .flow-mode-btn").forEach((btn) => {
      btn.onclick = () => setMode(btn.dataset.flowMode);
    });
    document.querySelectorAll("#flashMethodCard button[data-flash-method]").forEach((btn) => {
      btn.onclick = () => setMethod(btn.dataset.flashMethod);
    });
    const bsel = $("#flashBoard");
    if (bsel) bsel.onchange = () => {
      fillFlashProjects(); refreshFlashArtifacts(); refreshProjectFlags();
    };
    const psel = $("#flashProject");
    if (psel) psel.onchange = () => { refreshFlashArtifacts(); refreshProjectFlags(); };
    const use = $("#btnFlashUseArtifact");
    if (use) use.onclick = () => { useFlashArtifact(); };

    // 自己上傳 .bin 時亦同步 state.espFile（ESPTOOL method 都用同一份）
    const fwPicker = $("#fwPicker");
    if (fwPicker) fwPicker.addEventListener("change", (e) => {
      const f = e.target.files && e.target.files[0];
      if (f) { pickEspFile(f); markUploadedFile(f); }
    });
    const fwDrop = $("#fwDrop");
    if (fwDrop) fwDrop.addEventListener("drop", (e) => {
      const f = e.dataTransfer && e.dataTransfer.files && e.dataTransfer.files[0];
      if (f) { pickEspFile(f); markUploadedFile(f); }
    });
    document.addEventListener("espwm:build-info", () => { syncFromBuildInfo(); });
    document.addEventListener("espwm:build-done", (e) => { onBuildDone(e.detail); });

    setMethod("ota");
    syncFromBuildInfo();
    setMode("flash");
  }

  document.addEventListener("DOMContentLoaded", () => setTimeout(bind, 0));

  return { setMode, setMethod, refreshFlashArtifacts, syncFromBuildInfo };
})();
