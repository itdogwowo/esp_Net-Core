/* ESP WebMaster — 新增版型（由同 chip 的 template board copy 入 web ports 副本）
 *
 * 只寫 web_tools/webmaster/catalog/ports；背景 API：
 * POST /api/build/catalog/board/new {template, name, confirm:true}
 * 成功後 board 清單 refresh，UI 自動揀新版型（其 default project 亦已 clone）。
 */
"use strict";

const BoardUI = (function () {
  const S = { busy: false };

  function setHint(sel, text, tone) {
    const el = $(sel);
    if (!el) return;
    el.textContent = text || "";
    el.style.color = tone === "err" ? "var(--danger)"
      : (tone === "ok" ? "var(--success)" : "");
  }

  function setState(text, tone) {
    const el = $("#newBoardState");
    if (!el) return;
    el.textContent = text;
    el.className = "chip" + (tone ? " " + tone : "");
  }

  function templateBoard() {
    const sel = $("#newBoardTemplate");
    const info = (typeof BuildApi !== "undefined") ? BuildApi.info() : null;
    if (!sel || !info) return null;
    return (info.boards || []).find((b) => b.name === sel.value) || null;
  }

  function updateHint() {
    const b = templateBoard();
    const inp = $("#newBoardName");
    if (!b) {
      setHint("#newBoardHint", "未有模板版型 — 先等 build info 載入。", "");
      return;
    }
    const prefix = String(b.name || "").split("-").slice(0, 2).join("-");
    if (inp) inp.placeholder = "例如 " + prefix + "-MyBoard";
    setHint("#newBoardHint",
      "模板 " + b.name + "（" + (b.chip || "") + "）→ 新版型名要 " + prefix + "- 開頭；會 clone board folder＋一個預設 project。", "");
  }

  function fillTemplates() {
    const sel = $("#newBoardTemplate");
    if (!sel) return;
    const info = (typeof BuildApi !== "undefined") ? BuildApi.info() : null;
    const boards = (info && info.boards) || [];
    const prev = sel.value;
    sel.innerHTML = "";
    boards.forEach((b) => {
      const o = document.createElement("option");
      o.value = b.name;
      o.textContent = b.name + (b.chip ? "  [" + b.chip + "]" : "");
      sel.appendChild(o);
    });
    let pick = prev;
    if (!pick || !boards.some((b) => b.name === pick)) {
      const bs = $("#buildBoard");
      pick = (bs && boards.some((b) => b.name === bs.value)) ? bs.value
        : ((boards[0] && boards[0].name) || "");
    }
    if (pick) sel.value = pick;
    updateHint();
  }

  async function createBoard() {
    if (S.busy) return;
    const nameEl = $("#newBoardName");
    const tsel = $("#newBoardTemplate");
    const name = (nameEl ? nameEl.value : "").trim();
    const template = tsel ? tsel.value : "";
    if (!template) { setHint("#newBoardHint", "先揀模板版型", "err"); return; }
    if (!name) { setHint("#newBoardHint", "要輸入新版型名稱", "err"); return; }
    if (!confirm("由模板「" + template + "」複製新版型「" + name + "」入 WebMaster ports 副本？\n\n"
      + "會 copy board.json／driver／wiring／sdkconfig＋一個同名 default project；\n"
      + "只寫 web_tools/webmaster/catalog/ports，唔會改主程式 ports/。")) return;
    const btn = $("#btnBoardCreate");
    S.busy = true;
    if (btn) btn.disabled = true;
    setHint("#newBoardHint", "建立新版型中…", "");
    try {
      await api("/api/build/catalog/board/new", {
        method: "POST",
        headers: { "Content-Type": "application/json" },
        body: JSON.stringify({ template, name, confirm: true }),
      });
      toast("已新增版型：" + name + "（WebMaster 副本）", "ok", 5000);
      logLine("CATALOG 新增版型：" + name + "（由 " + template + " 複製，含預設 project）", "info");
      if (nameEl) nameEl.value = "";
      await BuildApi.loadInfo(true);
      const bs = $("#buildBoard");
      if (bs) {
        bs.value = name;
        bs.dispatchEvent(new Event("change"));
      }
      setState("已新增 " + name, "led");
      setHint("#newBoardHint",
        "已新增 " + name + " 並揀選（連預設 project 副本）；可再改 project 細節或直接 Build。", "ok");
    } catch (e) {
      setHint("#newBoardHint", "新增版型失敗：" + e.message, "err");
      setState("新增失敗", "err");
      toast("新增版型失敗：" + e.message, "err", 9000);
    } finally {
      S.busy = false;
      if (btn) btn.disabled = false;
    }
  }

  function bind() {
    if (!$("#newBoardCard")) return;
    document.addEventListener("espwm:build-info", fillTemplates);
    const t = $("#newBoardTemplate");
    if (t) t.onchange = updateHint;
    const btn = $("#btnBoardCreate");
    if (btn) btn.onclick = () => { createBoard(); };
    fillTemplates();
  }

  document.addEventListener("DOMContentLoaded", () => setTimeout(bind, 0));

  return { refresh: fillTemplates };
})();
