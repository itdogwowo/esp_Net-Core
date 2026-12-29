/* ESP WebMaster — 中央工具 Project 細節設定（只改 web_tools/webmaster/catalog/ports 副本）
 *
 * 為什麼要呢個：WebMaster 有自己嘅 ports 副本（web_catalog.py）之後，可以喺網頁入面
 * 改 project.json flags（tft/lvgl/player/pixel/wifi）、data/config/*.json 細節、同由一個
 * 模板 copy 新 project；全部只寫副本，唔會改主程式 ports/。
 *
 * 同 61-build.js 的介面：佢 loadInfo 完 dispatch `espwm:build-info`（detail=info），
 * 揀完 board/project dispatch `espwm:build-selection`（detail={board,project}）。
 */
"use strict";

const CatalogUI = (function () {
  const S = {
    info: null,
    board: "",
    project: "",
    data: null,
    seq: 0,
    wantFile: "",
  };

  function setHint(sel, text, tone) {
    const el = $(sel);
    if (!el) return;
    el.textContent = text || "";
    el.style.color = tone === "err" ? "var(--danger)"
      : (tone === "warn" ? "var(--amber)" : (tone === "ok" ? "var(--success)" : ""));
  }

  function setState(text, tone) {
    const el = $("#projCatalogState");
    if (!el) return;
    el.textContent = text;
    el.className = "chip" + (tone ? " " + tone : "");
  }

  function boardInfo() {
    if (!S.info) return null;
    return (S.info.boards || []).find((b) => b.name === S.board) || null;
  }

  function resolvedProject() {
    const b = boardInfo();
    if (!b) return "";
    const ps = b.projects || [];
    const sel = $("#buildProject");
    const val = sel ? sel.value : "";
    if (val && ps.some((p) => p.name === val)) return val;
    const def = ps.find((p) => p.default) || ps.find((p) => p.name === b.name) || ps[0];
    return def ? def.name : "";
  }

  /* project.json 有效 build flags；舊 display=true → tft+lvgl（兼容未 migrate 的舊檔）。 */
  function effectiveFlags(pj) {
    const out = { tft: false, lvgl: false, player: false, pixel: false, wifi: false };
    if (!pj) return out;
    const legacy = (typeof pj.tft !== "boolean" && typeof pj.lvgl !== "boolean"
      && typeof pj.display === "boolean") ? pj.display : false;
    out.tft = typeof pj.tft === "boolean" ? pj.tft : legacy;
    out.lvgl = typeof pj.lvgl === "boolean" ? pj.lvgl : legacy;
    out.player = !!pj.player;
    out.pixel = !!pj.pixel;
    out.wifi = !!pj.wifi;
    return out;
  }

  function showEmpty(msg, tone) {
    S.data = null;
    const ed = $("#projCatalogEditor");
    if (ed) ed.classList.add("hidden");
    setHint("#projCatalogHint", msg, tone || "");
    setState(tone === "err" ? "讀取失敗" : "未選擇", tone === "err" ? "err" : "amber");
  }

  async function refresh() {
    S.info = (typeof BuildApi !== "undefined") ? BuildApi.info() : null;
    const bsel = $("#buildBoard");
    S.board = bsel ? bsel.value : "";
    S.project = resolvedProject();
    if (!S.info || !S.board) {
      showEmpty("先喺 Step 1 揀版型／Project；呢度只改 WebMaster ports 副本。");
      return;
    }
    if (!S.project) {
      showEmpty("呢塊板未有 project；可以用 Step 1 下面「＋ 新增 project」建立一個副本。");
      return;
    }
    const seq = ++S.seq;
    setState("讀取中…", "amber");
    try {
      const r = await api("/api/build/catalog/project?board=" + encodeURIComponent(S.board)
        + "&project=" + encodeURIComponent(S.project));
      if (seq !== S.seq) return;
      S.data = r.data || null;
      if (!S.data) { showEmpty("搵唔到 project 細節"); return; }
      renderDetails();
    } catch (e) {
      if (seq !== S.seq) return;
      showEmpty("讀 project 細節失敗：" + e.message, "err");
    }
  }

  function renderDetails() {
    const d = S.data;
    if (!d) return;
    const ed = $("#projCatalogEditor");
    if (ed) ed.classList.remove("hidden");
    const pj = d.projectJson || {};
    const ef = effectiveFlags(pj);
    $("#projName").value = d.project;
    $("#projBoard").value = d.board.name + "  [" + d.board.chip + "]";
    $("#projTft").checked = ef.tft;
    $("#projLvgl").checked = ef.lvgl;
    $("#projPlayer").checked = ef.player;
    $("#projPixel").checked = ef.pixel;
    $("#projWifi").checked = ef.wifi;
    setHint("#projCatalogHint",
      "只改所選 project 的 WebMaster ports 副本（" + (d.projectDir || "") + "）；主程式 ports/ 唔會變。"
      + "改完 project.json 後，要再按 Step 3 Build 才會反映。", "");
    setState(d.isDefault ? "已載入（default project）" : "已載入", "led");

    // 細節檔案清單
    const fsel = $("#projFileSelect");
    const prev = S.wantFile || fsel.value;
    fsel.innerHTML = "";
    for (const f of (d.editableFiles || [])) {
      const o = document.createElement("option");
      o.value = f;
      o.textContent = f;
      fsel.appendChild(o);
    }
    let pick = "";
    if ((d.editableFiles || []).includes(prev)) pick = prev;
    else if ((d.editableFiles || []).includes("data/config/system.json")) pick = "data/config/system.json";
    else if ((d.editableFiles || []).length) pick = d.editableFiles[0];
    fsel.value = pick;
    S.wantFile = "";
    if (pick) loadFile(true);
    else {
      $("#projFileContent").value = "";
      setHint("#projFileHint", "呢個 project 未有可編輯文字檔", "");
    }

    // 新 project 模板（同一板型的 projects）＋預設旗標跟目前 project
    const tsel = $("#newProjTemplate");
    tsel.innerHTML = "";
    for (const p of (d.board.projects || [])) {
      const o = document.createElement("option");
      o.value = p.name;
      o.textContent = p.name + (p.default ? "（default）" : "");
      tsel.appendChild(o);
    }
    if ((d.board.projects || []).some((p) => p.name === d.project)) tsel.value = d.project;
  }

  async function loadFile(silent) {
    if (!S.data) return;
    const path = $("#projFileSelect").value;
    if (!path) return;
    const d = S.data;
    setHint("#projFileHint", "讀取中…", "");
    try {
      const r = await api("/api/build/catalog/project/file?board=" + encodeURIComponent(d.board.name)
        + "&project=" + encodeURIComponent(d.project) + "&path=" + encodeURIComponent(path));
      $("#projFileContent").value = r.data.content || "";
      setHint("#projFileHint", "已讀取 " + r.data.path, "ok");
    } catch (e) {
      setHint("#projFileHint", "讀取失敗：" + e.message, "err");
      if (!silent) toast("讀取設定檔失敗：" + e.message, "err", 7000);
    }
  }

  async function saveProject() {
    if (!S.data) return;
    const d = S.data;
    const patch = {
      tft: !!$("#projTft").checked,
      lvgl: !!$("#projLvgl").checked,
      player: !!$("#projPlayer").checked,
      pixel: !!$("#projPixel").checked,
      wifi: !!$("#projWifi").checked,
    };
    if ((patch.lvgl || patch.player) && !patch.tft) {
      setHint("#projSaveHint", "lvgl／player 要 tft=true（LVGL／播放器都要 TFT 輸出）", "err");
      toast("lvgl／player 要 tft=true", "err", 7000);
      return;
    }
    setHint("#projSaveHint", "儲存中…", "");
    try {
      const r = await api("/api/build/catalog/project/save", {
        method: "POST",
        headers: { "Content-Type": "application/json" },
        body: JSON.stringify({ board: d.board.name, project: d.project, patch }),
      });
      const sync = (r.data && r.data.taskSync) || [];
      S.wantFile = $("#projFileSelect").value;
      const onNames = sync.filter((c) => c.to !== -2).map((c) => c.name);
      const offNames = sync.filter((c) => c.to === -2).map((c) => c.name);
      const syncParts = [];
      if (onNames.length) syncParts.push(onNames.join("、") + " → level 4");
      if (offNames.length) syncParts.push(offNames.join("、") + " → level -2");
      toast(sync.length
        ? ("已儲存 " + d.project + "；tasks.json 已聯動更新")
        : ("已儲存 " + d.project + " 的 project.json（WebMaster 副本）"),
        "ok", 6000);
      logLine("CATALOG project.json 已儲存：" + d.project + "（" + d.board.name + "）"
        + (sync.length ? "；聯動 " + sync.map((c) => c.name + " " + c.from + "→" + c.to).join("、") : ""),
        "info");
      await BuildApi.loadInfo(true);
      if (sync.length) {
        document.dispatchEvent(new CustomEvent("espwm:project-file-saved", {
          detail: { path: "data/config/tasks.json", changes: sync },
        }));
        setHint("#projSaveHint",
          "已儲存所選 project；tasks.json 已聯動：" + syncParts.join("；")
          + "。再按 Step 3 Build 才會影響 firmware。", "ok");
      } else {
        setHint("#projSaveHint",
          "已儲存到所選 project（WebMaster 副本）；再按 Step 3 Build 才會影響 firmware。", "ok");
      }
    } catch (e) {
      setHint("#projSaveHint", "儲存失敗：" + e.message, "err");
      toast("儲存 project.json 失敗：" + e.message, "err", 9000);
    }
  }

  async function saveFile() {
    if (!S.data) return;
    const d = S.data;
    const path = $("#projFileSelect").value;
    if (!path) { setHint("#projFileHint", "先揀檔案", "err"); return; }
    const content = $("#projFileContent").value;
    setHint("#projFileHint", "儲存中…", "");
    try {
      const r = await api("/api/build/catalog/project/file", {
        method: "POST",
        headers: { "Content-Type": "application/json" },
        body: JSON.stringify({ board: d.board.name, project: d.project, path,
                               content }),
      });
      S.wantFile = path;
      toast("已儲存 " + path + "（WebMaster 副本）", "ok", 5000);
      logLine("CATALOG 設定檔已儲存：" + d.project + " / " + path, "info");
      await loadFile(true);
      await BuildApi.loadInfo(true);
      const warns = (r.data && r.data.warnings) || [];
      setHint("#projFileHint", "已寫入 " + path + "（" + (r.data.size || 0) + " B）"
        + (warns.length ? "；提醒：" + warns.join("；") : ""),
        warns.length ? "warn" : "ok");
      if (warns.length) toast("已寫入，但有提醒：" + warns[0], "warn", 8000);
      // 62-config.js 的結構化表單要跟住 raw 儲存結果重新讀（同一份檔）。
      document.dispatchEvent(new CustomEvent("espwm:project-file-saved",
        { detail: { board: d.board.name, project: d.project, path } }));
    } catch (e) {
      setHint("#projFileHint", "儲存失敗：" + e.message, "err");
      toast("儲存設定檔失敗：" + e.message, "err", 9000);
    }
  }

  async function createProject() {
    if (!S.data) return;
    const d = S.data;
    const name = $("#newProjName").value.trim();
    if (!name) { setHint("#newProjHint", "要輸入新 project 名稱", "err"); return; }
    const template = $("#newProjTemplate").value || d.project;
    if (!confirm("喺 WebMaster ports 副本新增 project「" + name + "」？\n\n"
      + "由 " + template + " 複製一份（同一塊板 " + d.board.name + "）；\n"
      + "功能開關 flags（tft／lvgl／player／pixel／wifi）同 data/config 會一齊 copy；\n"
      + "建立後自動揀選，可去 Step 2 改功能開關。\n"
      + "只寫 web_tools/webmaster/catalog/ports，唔會改主程式 ports/ 或原本 project。")) return;
    setHint("#newProjHint", "建立中…", "");
    try {
      await api("/api/build/catalog/project/new", {
        method: "POST",
        headers: { "Content-Type": "application/json" },
        body: JSON.stringify({ board: d.board.name, name, template, confirm: true }),
      });
      toast("已新增 project：" + name + "（WebMaster 副本）", "ok", 5000);
      logLine("CATALOG 新增 project：" + name + "（板 " + d.board.name + "）", "info");
      $("#newProjName").value = "";
      S.wantFile = "";
      await BuildApi.loadInfo(true);
      const ps = $("#buildProject");
      if (ps) {
        ps.value = name;
        ps.dispatchEvent(new Event("change"));
      }
      setProjTab("features");
      setHint("#newProjHint", "已新增 " + name + " 並自動揀選；已帶到 Step 2「功能開關」，可再改 flags／設定。", "ok");
      // 建立完收起管理面板，焦點返回 Step 2 的所選 project。
      const toggle = $("#btnToggleNewProject");
      if (toggle && toggle.getAttribute("aria-expanded") === "true") toggle.click();
    } catch (e) {
      setHint("#newProjHint", "新增失敗：" + e.message, "err");
      toast("新增 project 失敗：" + e.message, "err", 9000);
    }
  }

  /* Project 設定分頁：功能開關／結構化設定／原始檔案，一次只展開一個 pane。 */
  function setProjTab(name) {
    const want = ["features", "structured", "raw"].includes(name) ? name : "features";
    $$("#projTabs .proj-tab").forEach((btn) => {
      const on = btn.dataset.projTab === want;
      btn.classList.toggle("active", on);
      btn.setAttribute("aria-selected", on ? "true" : "false");
      btn.setAttribute("tabindex", on ? "0" : "-1");
    });
    for (const [k, id] of [["features", "#projPaneFeatures"],
      ["structured", "#projPaneStructured"], ["raw", "#projPaneRaw"]]) {
      const el = $(id);
      if (el) el.classList.toggle("hidden", k !== want);
    }
  }

  function bind() {
    if (!$("#projCatalogCard")) return;
    document.addEventListener("espwm:build-info", () => { refresh(); });
    document.addEventListener("espwm:build-selection", () => { refresh(); });
    $$("#projTabs .proj-tab").forEach((btn) => {
      btn.onclick = () => setProjTab(btn.dataset.projTab);
      btn.onkeydown = (e) => {
        if (e.key !== "ArrowLeft" && e.key !== "ArrowRight") return;
        const tabs = $$("#projTabs .proj-tab");
        const i = tabs.indexOf(btn);
        const next = tabs[(i + (e.key === "ArrowRight" ? 1 : tabs.length - 1)) % tabs.length];
        if (!next) return;
        e.preventDefault();
        setProjTab(next.dataset.projTab);
        next.focus();
      };
    });
    setProjTab("features");
    const save = $("#btnProjSave");
    if (save) save.onclick = () => { saveProject(); };
    const load = $("#btnProjFileLoad");
    if (load) load.onclick = () => { loadFile(false); };
    const saveF = $("#btnProjFileSave");
    if (saveF) saveF.onclick = () => { saveFile(); };
    const fsel = $("#projFileSelect");
    if (fsel) fsel.onchange = () => { loadFile(true); };
    const create = $("#btnProjCreate");
    if (create) create.onclick = () => { createProject(); };
    refresh();
  }

  document.addEventListener("DOMContentLoaded", () => setTimeout(bind, 0));

  return { refresh: refresh };
})();
