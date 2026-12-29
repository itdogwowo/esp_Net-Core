/* ESP WebMaster — 建置（repo 根 make.py）＋一鍵 OTA
 *
 * 為什麼由 server 起 build：板子真相喺 `ports/`、project 喺 `ports/project/`，
 * 只有 repo 根 `make.py build` 識得砌命令。瀏覽器冇檔案系統，所以只可以叫
 * server 跑（POST /api/build），再將 stdout/stderr 顯示出嚟。
 *
 * 一鍵 OTA：GET /api/build/artifact 拿 blob → POST 現有 /api/firmware（binary body），
 * 唔會另開一條燒錄路徑。
 *
 * 載入次序由 static/index.html 的 <script> 決定；全部係傳統 script（唔用 module）。
 */
"use strict";

const BuildApi = (function () {
  const S = {
    info: null,       // GET /api/build/info 的 data
    last: null,       // 最近一次 build 的 result
    busy: false,
    loading: null,    // in-flight loadInfo promise（避免重複請求）
    jobId: null,      // 背景 job id（GET /api/build/job）
    jobSince: 0,      // 已讀行數
    totalLines: 0,
    logLines: [],     // 即時累積的 build stdout（最多保留 6000 行）
    progressFrac: 0,  // 由 ninja `[k/n]` 解析的進度 0..1
    progressTotal: 0, // 進度以最大 n 為主（build 有多段 ninja：bootloader 等）
  };

  function setChip(sel, text, tone) {
    const node = $(sel);
    if (!node) return;
    node.textContent = text;
    node.className = "chip" + (tone ? " " + tone : "");
  }

  function fmtSeconds(n) {
    const v = Number(n) || 0;
    return v >= 60 ? (v / 60).toFixed(1) + " min" : v.toFixed(1) + " s";
  }

  function buildProgressShow(pct, text, tone) {
    const wrap = $("#buildProgressWrap");
    if (wrap) wrap.classList.remove("hidden");
    const bar = $("#buildProgress");
    if (bar) {
      bar.style.width = Math.max(0, Math.min(100, pct)) + "%";
      bar.style.background = tone === "err" ? "var(--danger)"
        : (tone === "ok" ? "var(--success)" : "");
    }
    const txt = $("#buildProgressText");
    if (txt) txt.textContent = text || "";
  }

  function buildProgressFromLines(lines) {
    for (const ln of (lines || [])) {
      const m = /^\s*\[(\d+)\s*\/\s*(\d+)\]/.exec(ln);
      if (!m) continue;
      const cur = parseInt(m[1], 10);
      const tot = parseInt(m[2], 10);
      if (tot <= 0 || cur < 0 || cur > tot) continue;
      // bootloader 係另一段細 ninja（例如 x/80）；唔好令佢 100% 就當成個 build 完成。
      // 以最大 n（主 firmware ninja）為準；見到更大 n 就重新計。
      if (tot > (S.progressTotal || 0)) {
        S.progressTotal = tot;
        S.progressFrac = 0;
      }
      if (tot === S.progressTotal) {
        S.progressFrac = Math.max(S.progressFrac || 0, cur / tot);
      }
    }
    return S.progressFrac || 0;
  }

  function appendBuildLines(lines) {
    if (!lines || !lines.length) return;
    S.logLines = S.logLines.concat(lines);
    if (S.logLines.length > 6000) S.logLines = S.logLines.slice(-6000);
    renderLog(S.logLines);
  }

  function boardInfo(name) {
    return ((S.info && S.info.boards) || []).find((b) => b.name === name) || null;
  }

  function projectOptions() {
    const board = $("#buildBoard");
    const b = boardInfo(board ? board.value : "");
    return (b && b.projects) || [];
  }

  // ── 下拉選單 ─────────────────────────────────────────
  function fillProjects(keep) {
    const sel = $("#buildProject");
    if (!sel) return;
    const want = keep !== undefined ? keep : sel.value;
    sel.innerHTML = "";
    const auto = document.createElement("option");
    auto.value = "";
    auto.textContent = "（default project）";
    sel.appendChild(auto);
    projectOptions().forEach((p) => {
      const o = document.createElement("option");
      o.value = p.name;
      o.textContent = p.name + (p.default ? "（default）" : "");
      sel.appendChild(o);
    });
    if (want && projectOptions().some((p) => p.name === want)) sel.value = want;
    sel.onchange = notifyBuildSelection;
    notifyBuildSelection();
  }

  function fillBoards() {
    const sel = $("#buildBoard");
    if (!sel || !S.info) return;
    const keep = sel.value;
    sel.innerHTML = "";
    ((S.info && S.info.boards) || []).forEach((b) => {
      const o = document.createElement("option");
      o.value = b.name;
      o.textContent = b.name + (b.chip ? "  [" + b.chip + "]" : "");
      sel.appendChild(o);
    });
    if (keep && (S.info.boards || []).some((b) => b.name === keep)) {
      sel.value = keep;
    } else {
      // 預設揀 S3 Matrix（8×8 / 64 px：mode 模擬器同 Show 流程都係佢）
      const prefer = (S.info.boards || []).find((b) => /S3-Matrix/.test(b.name))
        || (S.info.boards || [])[0];
      if (prefer) sel.value = prefer.name;
    }
    sel.onchange = () => fillProjects("");
    fillProjects();
  }

  function renderBackendHint() {
    const hint = $("#buildBackendHint");
    const sel = $("#buildBackend");
    if (!hint || !sel || !S.info) return;
    const list = S.info.backends || [];
    const chosen = sel.value === "auto"
      ? (list.find((x) => x.id === S.info.defaultBackend) || list[0])
      : list.find((x) => x.id === sel.value);
    if (!chosen) {
      hint.textContent = "冇可用建置方式 — 去「環境」頁睇缺咩";
      return;
    }
    hint.textContent = (sel.value === "auto" ? "自動 → " : "")
      + (chosen.label || chosen.id || "")
      + (chosen.ok ? "：" + (chosen.detail || "") : "（唔可用：" + (chosen.detail || "") + "）");
  }

  function fillBackends() {
    const sel = $("#buildBackend");
    if (!sel || !S.info) return;
    const keep = sel.value || "auto";
    sel.innerHTML = "";
    const auto = document.createElement("option");
    auto.value = "auto";
    auto.textContent = "自動（WSL 優先，本機後備）";
    sel.appendChild(auto);
    for (const b of (S.info.backends || [])) {
      const o = document.createElement("option");
      o.value = b.id;
      o.textContent = (b.label || b.id) + (b.ok ? "" : "（唔可用）");
      o.disabled = !b.ok;
      o.title = b.detail || "";
      sel.appendChild(o);
    }
    const exists = [].some.call(sel.options, (o) => o.value === keep && !o.disabled);
    sel.value = exists ? keep : "auto";
    sel.onchange = renderBackendHint;
    renderBackendHint();
  }

  function renderCatalogInfo() {
    const el = $("#buildCatalogInfo");
    if (!el) return;
    const c = (S.info && S.info.catalog) || {};
    if (!c.exists) {
      el.textContent = "選項來源：未建立 WebMaster ports 副本 — 按『匯入 ports』由主程式 ports/ 匯入一份";
      el.style.color = "var(--amber)";
      return;
    }
    const when = c.capturedAt ? String(c.capturedAt).replace("T", " ").slice(0, 19) : "?";
    let text = "選項來源：WebMaster 自有 ports 副本（" + (c.boardCount || 0) + " 板／"
      + (c.projectCount || 0) + " project" + (c.files ? "，" + c.files + " 檔" : "")
      + "；匯入 " + when + "）— build 用副本，唔讀主程式 ports";
    if (c.sourceChanged) text += " · 副本同主程式 ports 有差異（可能已客製化）；按「匯入 ports」會用主程式覆蓋副本";
    el.textContent = text;
    el.style.color = c.sourceChanged ? "var(--amber)" : "";
  }

  function renderInfo() {
    if (!S.info) return;
    const backends = S.info.backends || [];
    const chosen = backends.find((b) => b.id === S.info.defaultBackend) || null;
    const idfPath = (chosen && chosen.idf) ? chosen.idf : (S.info.idfPath || "");
    setChip("#buildIdf", idfPath ? "IDF 已找到" : "IDF 未找到",
      idfPath ? "led" : "amber");
    const idf = $("#buildIdf");
    if (idf) {
      idf.title = (chosen && chosen.detail)
        || S.info.idfPath || "（IDF_PATH／~/esp/esp-idf／<repo>/.idf/esp-idf）";
    }
    if (!S.busy) {
      if (!(S.info.catalog && S.info.catalog.exists)) {
        setChip("#buildState", "ports 副本未建立", "amber");
      } else if (S.info.canBuild) {
        setChip("#buildState", "就緒（" + ((S.info.boards || []).length) + " 塊板）", "led");
      } else {
        setChip("#buildState", S.info.makePyExists ? "冇可用建置方式" : "make.py 缺失", "amber");
      }
    }
    renderCatalogInfo();
    renderBackendHint();
    refreshButtons();
  }

  // ── GET /api/build/info ──────────────────────────────
  function loadInfo(quiet) {
    if (S.loading) return S.loading;
    S.loading = (async () => {
      const st = $("#buildState");
      if (st && !S.busy) st.textContent = "讀取環境…";
      try {
      const r = await api("/api/build/info");
      S.info = r.data || {};
      fillBoards();
      fillBackends();
      renderInfo();
      document.dispatchEvent(new CustomEvent("espwm:build-info", { detail: S.info }));
        return S.info;
      } catch (e) {
        setChip("#buildState", "讀唔到 build 環境", "amber");
        if (!quiet) toast("讀 /api/build/info 失敗：" + e.message, "err", 8000);
        return null;
      } finally {
        S.loading = null;
      }
    })();
    return S.loading;
  }

  function selectedOptions() {
    const boardSel = $("#buildBoard");
    const projSel = $("#buildProject");
    return {
      board: boardSel ? boardSel.value : "",
      project: projSel ? projSel.value : "",
      tests: !!($("#buildTests") && $("#buildTests").checked),
      fresh: !!($("#buildFresh") && $("#buildFresh").checked),
      backend: ($("#buildBackend") && $("#buildBackend").value) || "auto",
    };
  }

  function notifyBuildSelection() {
    document.dispatchEvent(new CustomEvent("espwm:build-selection", {
      detail: selectedOptions(),
    }));
  }

  function renderLog(lines, max) {
    const pre = $("#buildLog");
    if (!pre) return;
    const limit = max || 1200;
    const shown = lines.length > limit ? lines.slice(-limit) : lines;
    pre.textContent = (lines.length > limit
      ? "（只顯示最後 " + limit + " 行，共 " + lines.length + " 行）\n" : "")
      + shown.join("\n");
  }

  function renderResult(r) {
    if (!r) return;
    S.last = r;
    renderLog(r.lines || []);
    const art = $("#buildArtifact");
    if (art) {
      art.textContent = r.artifact
        ? ("產物：" + r.artifact + " · " + fmtBytes(r.size))
        : "產物：冇";
      art.title = r.artifact || "";
    }
    setChip("#buildState",
      r.ok ? "建置成功（" + fmtSeconds(r.elapsed) + "）" : "建置失敗（rc=" + r.returncode + "）",
      r.ok ? "led" : "amber");
    refreshButtons();
  }

  function refreshButtons() {
    const ota = $("#btnBuildOta");
    if (ota) ota.disabled = S.busy || !(S.last && S.last.ok && S.last.artifact);
    const flowOta = $("#btnFlowOta");
    if (flowOta) flowOta.disabled = !(S.last && S.last.ok && S.last.artifact);
    const build = $("#btnBuild");
    if (build) {
      build.disabled = S.busy || !(S.info && S.info.canBuild)
        || !(S.info && S.info.catalog && S.info.catalog.exists);
      build.textContent = S.busy ? "建置中…" : "Build";
    }
    const catBtn = $("#btnBuildCatalogSync");
    if (catBtn) catBtn.disabled = S.busy;
  }

  async function syncCatalog() {
    if (S.busy) { toast("建置中，完成後再匯入 ports", "warn", 4000); return; }
    if (!confirm("由主程式 ports/ 重新匯入一份副本到 WebMaster 目錄？\n\n"
      + "會覆蓋網頁內部副本（web_tools/webmaster/catalog/ports）；\n"
      + "唔會改主程式 ports/。")) return;
    try {
      const r = await api("/api/build/catalog/sync", {
        method: "POST",
        headers: { "Content-Type": "application/json" },
        body: JSON.stringify({ confirm: true }),
      });
      const d = (r && r.data) || {};
      toast("已匯入 WebMaster ports 副本：" + d.boards + " 板／" + d.projects + " project", "ok", 5000);
      logLine("PORTS 副本已匯入：" + (d.boards || 0) + " 板／" + (d.projects || 0) + " project", "info");
      await loadInfo(true);
      document.dispatchEvent(new CustomEvent("espwm:catalog-synced"));
    } catch (e) {
      toast("匯入 ports 失敗：" + e.message, "err", 9000);
    }
  }

  // ── 背景 build job（POST /api/build/start → GET /api/build/job?since=N）──
  async function pollBuildOnce() {
    let snap;
    try {
      const r = await api(`/api/build/job?since=${S.jobSince}`);
      snap = (r && r.data) || {};
    } catch (e) {
      S.busy = false;
      setChip("#buildState", "讀唔到建置狀態", "err");
      buildProgressShow(S.progressFrac ? S.progressFrac * 100 : 3,
        "✘ 讀唔到建置狀態：" + e.message, "err");
      refreshButtons();
      return null;
    }
    if (snap.id && S.jobId && snap.id !== S.jobId) {
      S.busy = false;
      setChip("#buildState", "已有另一個建置", "amber");
      refreshButtons();
      return null;
    }
    if (snap.id) S.jobId = snap.id;
    const incoming = snap.lines || [];
    if (incoming.length) {
      appendBuildLines(incoming);
      buildProgressFromLines(incoming);
    }
    S.jobSince = (snap.total != null) ? snap.total : (S.jobSince + incoming.length);
    S.totalLines = snap.total != null ? snap.total : S.jobSince;
    const elapsed = fmtSeconds(Number(snap.elapsed) || 0);
    if (snap.running) {
      setChip("#buildState", "建置中…（" + elapsed + "）", "amber");
      // 唔好 running 時就顯示 100%：最後 1–2 個 ninja step 仲有 linker／image 包裝。
      const pct = Math.min(99, Math.round((S.progressFrac || 0) * 100));
      if (S.progressFrac > 0) {
        buildProgressShow(Math.max(2, pct), "建置中… " + pct + "%（已讀 "
          + S.totalLines + " 行，" + elapsed + "）", "run");
      } else {
        buildProgressShow(3, "配置中／準備中…（已讀 " + S.totalLines
          + " 行，" + elapsed + "）", "run");
      }
      refreshButtons();
      return snap;
    }
    S.busy = false;
    const result = snap.result;
    if (result) {
      renderResult(result);
      if (result.ok) {
        buildProgressShow(100, "✔ 建置完成，用時 " + fmtSeconds(result.elapsed)
          + "（" + (result.lines ? result.lines.length : S.totalLines) + " 行）", "ok");
        toast("建置完成：" + (result.artifact || "（冇 archive）")
          + " · " + fmtSeconds(result.elapsed), "ok", 6000);
        logLine("BUILD 完成：" + result.board + (result.project ? " / " + result.project : "")
          + (result.backendLabel ? "（" + result.backendLabel + "）" : "")
          + (result.artifact ? " → " + result.artifact : ""), "info");
        // 固件頁引導流程（63-flow.js）聽這個事件 → 自動切去「燒錄」並預選新映像。
        document.dispatchEvent(new CustomEvent("espwm:build-done", { detail: result }));
      } else {
        buildProgressShow(Math.max(3, Math.round((S.progressFrac || 0) * 100)),
          "✘ 建置失敗（rc=" + result.returncode + "，用時 "
          + fmtSeconds(result.elapsed) + "）", "err");
        toast("建置失敗（rc=" + result.returncode + "），睇固件頁 Build 卡的 log", "err", 9000);
        logLine("BUILD 失敗（rc=" + result.returncode + "）", "err");
      }
    } else {
      setChip("#buildState", "建置失敗", "err");
      buildProgressShow(3, "✘ " + (snap.error || "建置失敗"), "err");
      toast("建置失敗：" + (snap.error || "unknown"), "err", 9000);
    }
    refreshButtons();
    return snap;
  }

  async function followBuildJob() {
    while (S.busy) {
      const snap = await pollBuildOnce();
      if (!snap) return null;
      if (!snap.running) return snap.result || null;
      await new Promise((resolve) => setTimeout(resolve, 500));
    }
    return null;
  }

  async function build(opts) {
    opts = opts || {};
    if (S.busy) throw new Error("已經有 build 喺跑");
    if (!S.info) await loadInfo(true);
    const sel = selectedOptions();
    const board = opts.board || sel.board;
    if (!board) throw new Error("先揀板（或按 ⟳ 重新讀環境）");
    const project = opts.project !== undefined ? (opts.project || "") : sel.project;
    const tests = opts.tests !== undefined ? !!opts.tests : sel.tests;
    const fresh = opts.fresh !== undefined ? !!opts.fresh : sel.fresh;
    const backend = opts.backend !== undefined ? (opts.backend || "auto") : sel.backend;

    S.busy = true;
    S.last = null;
    S.jobId = null;
    S.jobSince = 0;
    S.totalLines = 0;
    S.logLines = [];
    S.progressFrac = 0;
    S.progressTotal = 0;
    refreshButtons();
    setChip("#buildState", "送出建置請求…", "amber");
    const pre = $("#buildLog");
    const header = [
      "→ python make.py build " + board
        + (project ? " --project " + project : "")
        + (tests ? " --tests" : "") + (fresh ? " --fresh" : ""),
      "→ 建置方式：" + backend,
      "（背景建置：輸出會即時更新；最長 600 秒）",
    ];
    if (pre) pre.textContent = header.join("\n");
    buildProgressShow(2, "送出建置請求…", "run");
    const body = { board: board, project: project || null, tests: tests,
                   fresh: fresh, backend: backend };
    try {
      const r = await api("/api/build/start", {
        method: "POST",
        headers: { "Content-Type": "application/json" },
        body: JSON.stringify(body),
      });
      const snap = (r && r.data) || {};
      S.jobId = snap.id || null;
      S.jobSince = 0;
      S.logLines = header.slice();
      return await followBuildJob();
    } catch (e) {
      S.busy = false;
      setChip("#buildState", "開始建置失敗", "err");
      buildProgressShow(3, "✘ " + e.message, "err");
      if (pre) pre.textContent = "✘ " + e.message;
      toast("建置失敗：" + e.message, "err", 9000);
      refreshButtons();
      throw e;
    }
  }

  /** 重新載入頁面／server 已有 build 喺跑：黐返 job、繼續睇進度（唔好白等）。 */
  async function restoreBuildJob() {
    if (S.busy) return;
    let snap;
    try {
      const r = await api("/api/build/job?since=0");
      snap = (r && r.data) || {};
    } catch (_) { return; }
    if (!snap.id) return;
    if (snap.running) {
      S.busy = true;
      S.jobId = snap.id;
      S.jobSince = 0;
      S.totalLines = 0;
      S.logLines = [];
      S.progressFrac = 0;
      S.progressTotal = 0;
      // 頁面 reload 後，下拉顯示返真正跑緊嘅 backend（而唔係預設 auto）
      const bsel = $("#buildBackend");
      if (bsel && snap.backend) {
        const hit = [].some.call(bsel.options,
          (o) => o.value === snap.backend && !o.disabled);
        if (hit) { bsel.value = snap.backend; renderBackendHint(); }
      }
      refreshButtons();
      setChip("#buildState", "建置中…（重新連接）", "amber");
      buildProgressShow(3, "建置中…（重新連接，讀取現有輸出）", "run");
      await followBuildJob();
    } else if (snap.result && !S.last) {
      S.last = snap.result;
      renderResult(snap.result);
      if (snap.result.ok) {
        buildProgressShow(100, "✔ 上一次建置完成，用時 " + fmtSeconds(snap.result.elapsed), "ok");
      } else {
        buildProgressShow(3, "✘ 上一次建置失敗（rc=" + snap.result.returncode + "）", "err");
      }
    }
  }

  // ── 一鍵 OTA（現有 /api/firmware）────────────────────
  async function ota(opts) {
    opts = opts || {};
    const result = opts.build || S.last;
    if (!result || !result.artifact) {
      throw new Error("未有建好的 artifact：先按 Build");
    }
    if (!state.connected) {
      throw new Error("未連線：先去上面揀 port，或按『重新連線』");
    }
    const apply = opts.apply !== undefined
      ? !!opts.apply : !!($("#fwApply") && $("#fwApply").checked);
    const target = state.port || "目前裝置";
    if (!confirm("用剛建好的 image OTA 到 " + target + "？\n\n"
      + result.artifact + "（" + fmtBytes(result.size) + "）\n\n"
      + "OTA 期間唔好拔線。")) {
      return null;
    }
    const url = "/api/build/artifact?path=" + encodeURIComponent(result.artifact);
    const resp = await fetch(url);
    if (!resp.ok) throw new Error("讀 artifact 失敗：HTTP " + resp.status);
    const blob = await resp.blob();
    const qs = new URLSearchParams({ apply: apply ? "1" : "0" });
    if (result.chip) qs.set("expect_chip", result.chip);
    if (opts.progress) opts.progress(0, blob.size);
    const up = await api("/api/firmware?" + qs.toString(), {
      method: "POST",
      headers: { "Content-Type": "application/octet-stream" },
      body: blob,
    });
    const data = (up && up.data) || {};
    toast("OTA 完成：" + fmtBytes(data.size || blob.size)
      + " · " + (data.seconds || "?") + "s", "ok", 7000);
    logLine("OTA 完成：" + result.artifact + " → " + target, "ok");
    return up;
  }

  /* 版型／Project 管理面板：Step 1 只露出兩個掣，按需要先展開，
   * 避免新增表單同 build／project 設定撈埋一齊。 */
  function toggleManage(panelSel, btn) {
    const panel = $(panelSel);
    if (!panel) return;
    const open = panel.classList.contains("hidden");
    // 兩個管理面板係 accordion：開一個就收另一個，避免兩張表單同時佔版面。
    if (open) {
      const pair = panelSel === "#newBoardCard"
        ? ["#newProjectCard", "#btnToggleNewProject"]
        : ["#newBoardCard", "#btnToggleNewBoard"];
      const other = $(pair[0]);
      const otherBtn = $(pair[1]);
      if (other) other.classList.add("hidden");
      if (otherBtn) {
        otherBtn.setAttribute("aria-expanded", "false");
        otherBtn.classList.remove("active");
      }
    }
    panel.classList.toggle("hidden", !open);
    if (btn) {
      btn.setAttribute("aria-expanded", open ? "true" : "false");
      btn.classList.toggle("active", open);
    }
    if (open) {
      const reduce = window.matchMedia
        && window.matchMedia("(prefers-reduced-motion: reduce)").matches;
      panel.scrollIntoView({ block: "nearest", behavior: reduce ? "auto" : "smooth" });
    }
  }

  // ── 綁定 ────────────────────────────────────────────
  function bind() {
    const reload = $("#btnBuildReload");
    if (reload) reload.onclick = () => { loadInfo(); };
    const catBtn = $("#btnBuildCatalogSync");
    if (catBtn) catBtn.onclick = () => { syncCatalog(); };
    const nb = $("#btnToggleNewBoard");
    if (nb) nb.onclick = () => toggleManage("#newBoardCard", nb);
    const np = $("#btnToggleNewProject");
    if (np) np.onclick = () => toggleManage("#newProjectCard", np);
    const buildBtn = $("#btnBuild");
    if (buildBtn) buildBtn.onclick = () => { build().catch(() => {}); };
    const otaBtn = $("#btnBuildOta");
    if (otaBtn) {
      otaBtn.onclick = () => {
        ota().catch((e) => toast("OTA 失敗：" + e.message, "err", 9000));
      };
    }
    refreshButtons();
    loadInfo(true).then(() => restoreBuildJob());
  }

  document.addEventListener("DOMContentLoaded", () => setTimeout(bind, 0));

  return {
    loadInfo: loadInfo,
    build: build,
    ota: ota,
    refreshButtons: refreshButtons,
    info: () => S.info,
    last: () => S.last,
    busy: () => S.busy,
  };
})();
