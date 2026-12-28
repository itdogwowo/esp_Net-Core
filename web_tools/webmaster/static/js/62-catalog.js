/* ESP WebMaster — 中央工具 Project 細節設定（只改 web_tools/webmaster/catalog/ports 副本）
 *
 * 為什麼要呢個：WebMaster 有自己嘅 ports 副本（web_catalog.py）之後，可以喺網頁入面
 * 改 project.json（display/pixel/wifi/seed）、data/config/*.json 細節、同由一個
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
      showEmpty("先喺上面揀 board／project；呢度只改 WebMaster 自己嗰份副本。");
      return;
    }
    if (!S.project) {
      showEmpty("呢塊板未有 project；可以用下面「新增 project」建立一個副本。");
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
    $("#projName").value = d.project;
    $("#projBoard").value = d.board.name + "  [" + d.board.chip + "]";
    $("#projDisplay").checked = !!pj.display;
    $("#projPixel").checked = !!pj.pixel;
    $("#projWifi").checked = !!pj.wifi;
    $("#projSeed").value = (d.seed || []).join(", ");
    setHint("#projCatalogHint",
      "只改 WebMaster ports 副本（" + (d.projectDir || "") + "）；主程式 ports/ 唔會變。"
      + "改完 project.json 後，要再按上面 Build 才會反映。", "");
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
    $("#newProjDisplay").checked = !!pj.display;
    $("#newProjPixel").checked = !!pj.pixel;
    $("#newProjWifi").checked = !!pj.wifi;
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
      display: !!$("#projDisplay").checked,
      pixel: !!$("#projPixel").checked,
      wifi: !!$("#projWifi").checked,
      seed: $("#projSeed").value.split(",").map((s) => s.trim()).filter(Boolean),
    };
    setHint("#projSaveHint", "儲存中…", "");
    try {
      await api("/api/build/catalog/project/save", {
        method: "POST",
        headers: { "Content-Type": "application/json" },
        body: JSON.stringify({ board: d.board.name, project: d.project, patch }),
      });
      S.wantFile = $("#projFileSelect").value;
      toast("已儲存 " + d.project + " 的 project.json（WebMaster 副本）", "ok", 5000);
      logLine("CATALOG project.json 已儲存：" + d.project + "（" + d.board.name + "）", "info");
      await BuildApi.loadInfo(true);
      setHint("#projSaveHint", "已儲存到 WebMaster 副本；再按 Build 才會影響 firmware。", "ok");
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
    const fields = {
      display: !!$("#newProjDisplay").checked,
      pixel: !!$("#newProjPixel").checked,
      wifi: !!$("#newProjWifi").checked,
    };
    if (!confirm("喺 WebMaster ports 副本新增 project「" + name + "」？\n\n"
      + "由 " + template + " 複製一份（同一塊板 " + d.board.name + "）；\n"
      + "只寫 web_tools/webmaster/catalog/ports，唔會改主程式 ports/。")) return;
    setHint("#newProjHint", "建立中…", "");
    try {
      await api("/api/build/catalog/project/new", {
        method: "POST",
        headers: { "Content-Type": "application/json" },
        body: JSON.stringify({ board: d.board.name, name, template, fields, confirm: true }),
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
      setHint("#newProjHint", "已新增 " + name + " 並揀選；可再改細節或直接 Build。", "ok");
    } catch (e) {
      setHint("#newProjHint", "新增失敗：" + e.message, "err");
      toast("新增 project 失敗：" + e.message, "err", 9000);
    }
  }

  function bind() {
    if (!$("#projCatalogCard")) return;
    document.addEventListener("espwm:build-info", () => { refresh(); });
    document.addEventListener("espwm:build-selection", () => { refresh(); });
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
