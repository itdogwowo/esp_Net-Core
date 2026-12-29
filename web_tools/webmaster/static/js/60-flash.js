/* ESP WebMaster — 固件頁：NC4 OTA 與 ESPTOOL
 * OTA（0x22xx）同 esptool 燒錄（server 側放開序列埠再燒）。
 *
 * 載入次序由 static/index.html 的 <script> 決定；全部係傳統 script（唔用 module），
 * 所以唔需要 build step，直接用 file／http 都跑得。
 */
"use strict";

// ── OTA ───────────────────────────────────────────────
async function pickFirmware(file) {
  if (!file) return;
  state.fwFile = file;
  // 自己上傳嘅單一 .bin 冇 bootloader／分割表，唔可以當完整更新用。
  // FlowUI.useFlashArtifact() 載入 WebMaster build 時會再補返 artifactPath。
  state.artifactPath = "";
  state.artifactFull = false;
  const info = $("#fwInfo");
  info.classList.remove("hidden");
  info.textContent = `${file.name}\n${fmtBytes(file.size)}\n計算 SHA-256…`;
  $("#btnOta").disabled = false;
  try {
    const buf = await file.arrayBuffer();
    const digest = await crypto.subtle.digest("SHA-256", buf);
    const hex = Array.from(new Uint8Array(digest)).map((b) => b.toString(16).padStart(2, "0")).join("");
    info.textContent = `${file.name}\n${fmtBytes(file.size)} · sha256 ${hex}`;
  } catch (_) {
    info.textContent = `${file.name}\n${fmtBytes(file.size)}`;
  }
  syncFullUpdateButton();
}

/* 完整更新掣：只有「WebMaster build 嘅映像」＋已連線（非模擬）先可用。 */
function syncFullUpdateButton() {
  const btn = $("#btnFullFlash");
  if (!btn) return;
  const hasFull = !!(state.fwFile && state.artifactPath && state.artifactFull);
  btn.disabled = !(hasFull && state.connected && !state.sim);
  const hint = $("#fullUpdateHint");
  if (!hint) return;
  if (!hasFull) {
    hint.textContent = state.fwFile
      ? "完整更新需要「WebMaster build」收集好嘅 bootloader／分割表／app；自己上傳嘅單一 .bin 只可以用 OTA／ESPTOOL。"
      : "先喺上面揀 WebMaster build 出嘅映像；完整更新會用佢收集好嘅 bootloader＋分割表＋ota_data_initial＋app。";
  } else if (!state.connected) {
    hint.textContent = "已備妥完整 flash 檔；連線到要燒錄嘅板（download mode／ROM port）之後再按。";
  } else if (state.sim) {
    hint.textContent = "模擬模式唔可以做完整更新。";
  } else {
    hint.textContent = "完整更新（esptool）：bootloader＋分割表＋ota_data_initial＋app；要用 download mode／ROM port，會換分割表同 OTA 分區。";
  }
}

function chipFromName(name) {
  const n = (name || "").toLowerCase();
  if (n.includes("p4")) return "esp32p4";
  if (n.includes("s3") || n.includes("matrix")) return "esp32s3";
  if (n.includes("c3")) return "esp32c3";
  return "";
}

async function startOta() {
  if (!state.fwFile) return;
  const otaPort = state.port;

  // 安全鎖：S3/P4 都係 303A:4003；先對 sys.chip，唔啱就唔好推。
  const expected = chipFromName(state.fwFile.name);
  let actual = "";
  try {
    const st = await api("/api/status?keys=sys");
    actual = String(st.data?.sys?.chip || "").toLowerCase();
  } catch (_) {
    actual = "";
  }
  if (actual && expected && actual.replace(/[-_]/g, "") !== expected.replace(/[-_]/g, "")) {
    toast(`板子係 ${actual}，image 係 ${expected} — 拒絕 OTA`, "err", 9000);
    logLine(`OTA 拒絕：板子 ${actual} ≠ image ${expected}`, "err");
    return;
  }
  if (!actual) {
    if (!confirm("讀唔到 sys.chip（可能係舊 firmware）。\n真係確定 image 同板型一致？")) return;
  }
  if (!confirm(`開始 OTA：${state.fwFile.name}（${fmtBytes(state.fwFile.size)}）？\n燒錄期間唔好拔線。`)) return;

  const apply = $("#fwApply").checked ? 1 : 0;
  const q = `apply=${apply}` + (expected ? `&expect_chip=${expected}` : "");
  const xhr = new XMLHttpRequest();
  xhr.open("POST", `/api/firmware?${q}`);
  xhr.setRequestHeader("X-Actor", "ui");
  xhr.responseType = "json";
  $("#btnOta").disabled = true;
  $("#led").dataset.state = "busy";
  $("#otaResult").classList.remove("hidden");
  $("#otaResult").textContent = "上傳中…";
  xhr.upload.onprogress = (e) => {
    if (e.lengthComputable) setProgress("#otaProgress", "#otaProgressWrap", e.loaded, e.total);
  };
  xhr.onload = () => {
    $("#btnOta").disabled = false;
    $("#led").dataset.state = state.connected ? "idle" : "error";
    if (xhr.status >= 200 && xhr.status < 300) {
      const d = xhr.response?.data || {};
      $("#otaResult").textContent = fmtJson(d);
      toast("OTA 完成", "ok", 5000);
      logLine(`OTA 完成：${d.size} B，${d.seconds}s`, "ok");
      if (apply) {
        setConnected(false);
        logLine("板子重啟中，CDC 會短暫消失；完成後重新連線。", "warn");
        if (otaPort && otaPort !== "sim") {
          waitForReconnect(otaPort, { tries: 45, firstDelayMs: 1500 })
            .then((ok) => {
              if (ok) {
                toast("板子已重啟，已自動重連", "ok", 5000);
                logLine(`OTA 完成，已自動重連 ${otaPort}`, "ok");
              } else {
                toast("板子未回來：請按『連線／新增』", "err", 9000);
              }
            });
        }
      }
    } else {
      const detail = xhr.response?.detail;
      let msg = JSON.stringify(detail ?? xhr.statusText);
      if (detail && Array.isArray(detail.names)) {
        msg = detail.names.join(", ");
        if (detail.names.includes("err_begin_partition_conflict")) {
          msg += "（上次 OTA 中斷殘留；自動 ABORT 清唔到，請重新連線／重開板再試）";
        }
      }
      $("#otaResult").textContent = `失敗：${msg}`;
      toast(`OTA 失敗：${msg}`, "err", 8000);
      logLine(`OTA 失敗：${msg}`, "err");
    }
    setTimeout(() => $("#otaProgressWrap").classList.add("hidden"), 900);
  };
  xhr.onerror = () => {
    $("#btnOta").disabled = false;
    toast("OTA 網絡錯誤", "err");
  };
  xhr.send(state.fwFile);
}

/* 完整更新（esptool 全片）：用同一份 WebMaster build 收集出嘅 flash 檔。 */
function startFullFlash() {
  if (!state.fwFile || !state.artifactPath || !state.artifactFull) {
    toast("先揀一個 WebMaster build 出嘅映像（要有完整 flash 檔）", "warn", 6000);
    return;
  }
  if (!state.connected || state.sim) {
    toast("要先連線到要燒錄嘅真板（完整更新要 download mode／ROM port）", "warn", 6000);
    return;
  }
  const port = state.port;
  const chip = $("#espChip") ? $("#espChip").value.trim() : "";
  const baud = $("#espBaud") ? $("#espBaud").value.trim() : "460800";
  const before = $("#espBefore") ? $("#espBefore").value : "usb_reset";
  if (!confirm("完整更新（esptool）？\n\n"
    + state.artifactPath + "\n"
    + "會寫 bootloader＋分割表＋ota_data_initial＋app（同一般 app-only OTA 唔同）。\n"
    + "會經目前連線嘅 port：" + port + "\n"
    + "S3 TinyUSB CDC 要先入 download mode（BOOT 或 DFU）並揀 ROM port；\n"
    + "燒錄期間唔好拔線。繼續？")) return;
  const q = new URLSearchParams({
    path: state.artifactPath, baud: baud || "460800",
    chip, before: before || "usb_reset",
  });
  const xhr = new XMLHttpRequest();
  xhr.open("POST", `/api/flash/full?${q.toString()}`);
  xhr.setRequestHeader("X-Actor", "ui");
  xhr.responseType = "json";
  $("#btnFullFlash").disabled = true;
  $("#fullResult").classList.remove("hidden");
  $("#fullResult").textContent = "完整更新中…（bootloader＋分割表＋ota_data＋app）\n";
  xhr.onload = async () => {
    if (xhr.status >= 200 && xhr.status < 300) {
      const d = xhr.response || {};
      $("#fullResult").textContent += "\n" + fmtJson(d);
      toast("完整更新完成", "ok", 5000);
      logLine(`完整更新完成：${state.artifactPath}`, "ok");
    } else {
      const detail = xhr.response?.detail;
      const msg = typeof detail === "string" ? detail : JSON.stringify(detail ?? xhr.statusText);
      $("#fullResult").textContent += `\n失敗：${msg}`;
      toast(`完整更新失敗：${msg}`, "err", 9000);
      logLine(`完整更新失敗：${msg}`, "err");
    }
    setTimeout(() => $("#fullProgressWrap").classList.add("hidden"), 900);
    // esptool 完成後 server 已經嘗試連返；如果未返，再等佢重啟（同 port 情況）。
    try {
      let info = await api("/api/info");
      if (info.connected) {
        setConnected(true, info.port, info.sim);
        openWS();
        try { await refreshStatus(); } catch (_) { /* 舊 firmware 可能未起好 */ }
      } else if (port && port !== "sim" && xhr.status >= 200 && xhr.status < 300) {
        const ok = await waitForReconnect(port, { tries: 30 });
        if (!ok) toast("完整更新完成但板未回來：請按『連線／新增』", "warn", 9000);
      }
    } catch (_) { /* 手動重連 */ }
    syncFullUpdateButton();
  };
  xhr.onerror = () => {
    $("#fullResult").textContent += "\n失敗：網絡錯誤";
    toast("完整更新網絡錯誤", "err");
    syncFullUpdateButton();
  };
  xhr.send();
}


// ── ESPTOOL（ROM／USJ）────────────────────────────────
function pickEspFile(file) {
  if (!file) return;
  state.espFile = file;
  $("#espFileInfo").textContent = `${file.name} · ${fmtBytes(file.size)}`;
  $("#btnEspFlash").disabled = false;
  $("#espErase").checked = false;
}

function startEsptool() {
  if (state.sim) { toast("模擬模式唔可以 esptool 燒錄", "warn"); return; }
  const erase = $("#espErase").checked;
  if (!erase && !state.espFile) { toast("先揀 .bin（或勾選 erase）", "warn"); return; }
  if (!confirm(erase
    ? "只 erase flash？（所有資料／FAT 會清空）"
    : `ESPTOOL 燒錄 ${state.espFile.name} @ ${$("#espOffset").value}？\n燒錄期間會斷線，完成後自動重連。`)) return;

  const q = new URLSearchParams({
    offset: $("#espOffset").value || "0x0",
    baud: $("#espBaud").value || "460800",
    chip: $("#espChip").value || "",
    before: $("#espBefore").value || "usb_reset",
    erase: erase ? "1" : "0",
  });
  const xhr = new XMLHttpRequest();
  xhr.open("POST", `/api/flash/esptool?${q}`);
  xhr.setRequestHeader("X-Actor", "ui");
  xhr.responseType = "json";
  $("#btnEspFlash").disabled = true;
  $("#led").dataset.state = "busy";
  $("#espResult").classList.remove("hidden");
  $("#espResult").textContent = "esptool 啟動中…";
  setProgress("#espProgress", "#espProgressWrap", 0, 100);
  xhr.upload.onprogress = (e) => {
    if (e.lengthComputable) setProgress("#espProgress", "#espProgressWrap", e.loaded, e.total);
  };
  xhr.onload = async () => {
    $("#btnEspFlash").disabled = false;
    let msg = xhr.response?.detail ?? xhr.statusText;
    if (xhr.status >= 200 && xhr.status < 300) {
      $("#espResult").textContent = "ESPTOOL 完成";
      toast("ESPTOOL 完成", "ok", 5000);
      try {
        const info = await api("/api/info");
        setConnected(!!info.connected, info.port, info.sim);
        if (info.connected) { openWS(); await refreshStatus(); }
      } catch (_) { /* */ }
    } else {
      $("#espResult").textContent = `失敗：${JSON.stringify(msg)}`;
      toast(`ESPTOOL 失敗：${JSON.stringify(msg)}`, "err", 9000);
      setConnected(false);
    }
    $("#led").dataset.state = state.connected ? "idle" : "error";
    setTimeout(() => $("#espProgressWrap").classList.add("hidden"), 1200);
  };
  xhr.onerror = () => {
    $("#btnEspFlash").disabled = false;
    setConnected(false);
    toast("ESPTOOL 網絡錯誤", "err");
  };
  xhr.send(erase ? new Blob([]) : state.espFile);
}
