/* ESP WebMaster — 測試台：一鍵送指令 → 觀察 → 交接報告
 *
 * 計劃由 web_tools/testplans/*.json 提供（agent 寫）；本檔只做四件事：
 *   1) 列步驟（指令／觀察重點）  2) 送出（POST /api/cmd）
 *   3) 記錄人手觀察（正常／異常／唔確定＋備註）  4) 交接（POST /api/test/report）
 *
 * 進度存 localStorage（每個 plan 一份）；重新載入頁面唔會唔見。
 * 載入次序由 static/index.html 決定；傳統 script，冇 build step。
 */
"use strict";

const TestLab = (() => {
  const LS = "nc_testlab_v1";
  let plan = null, planFile = "", device = {}, steps = {}, startedAt = null, bound = false;

  const mk = (tag, cls, text) => {
    const n = document.createElement(tag);
    if (cls) n.className = cls;
    if (text != null) n.textContent = text;
    return n;
  };
  const nowLocal = () => {
    const d = new Date(), p = (n) => String(n).padStart(2, "0");
    return `${d.getFullYear()}-${p(d.getMonth() + 1)}-${p(d.getDate())} ` +
           `${p(d.getHours())}:${p(d.getMinutes())}:${p(d.getSeconds())}`;
  };
  const DEV_KEYS = ["chip", "fw", "app", "idf", "cid", "up_s", "heap", "h_ps", "rst"];
  const stepDef = (id) => (plan && plan.steps ? plan.steps.find((s) => s.id === id) : null) || {};
  const st = (id) => (steps[id] = steps[id] || {});
  const isDone = (s) => {
    const v = (steps[s.id] || {}).verdict;
    return !!v || !!(s.agentVerified && s.agentVerified.note);
  };
  const doneCount = () => (plan && plan.steps ? plan.steps.filter(isDone).length : 0);

  function loadSaved() {
    try {
      const s = JSON.parse(localStorage.getItem(LS) || "{}");
      if (s && plan && s.planId === plan.id) {
        steps = s.steps || {};
        startedAt = s.startedAt || null;
      } else {
        steps = {};
        startedAt = null;
      }
    } catch (_) {
      steps = {};
      startedAt = null;
    }
  }

  function save() {
    try {
      localStorage.setItem(LS, JSON.stringify({
        planId: plan && plan.id, steps, startedAt,
        updatedAt: new Date().toISOString(),
      }));
    } catch (_) { /* quota／私密模式：唔阻住 */ }
  }

  // ── 載入計劃 ────────────────────────────────────────
  async function load(file) {
    if (file) planFile = file;
    const q = planFile ? `?file=${encodeURIComponent(planFile)}` : "";
    const j = await api(`/api/test/plan${q}`);
    plan = j.data || {};
    planFile = j.file || planFile;
    if (!startedAt) startedAt = nowLocal();
    loadSaved();
    try {
      const s = await api("/api/status?keys=sys");
      const sys = (s.data && s.data.sys) || {};
      device = {};
      for (const k of DEV_KEYS) if (sys[k] !== undefined) device[k] = sys[k];
    } catch (_) {
      device = {};
    }
    await renderPlanList();
    render();
  }

  async function renderPlanList() {
    const sel = $("#testPlanFile");
    if (!sel) return;
    try {
      const j = await api("/api/test/plans");
      sel.innerHTML = "";
      for (const p of (j.data || [])) {
        const o = document.createElement("option");
        o.value = p.file;
        o.textContent = `${p.title}（${p.steps} 步）`;
        sel.appendChild(o);
      }
      sel.value = planFile;
    } catch (_) { /* 單一計劃都跑得 */ }
  }

  // ── 畫 UI ───────────────────────────────────────────
  function render() {
    const box = $("#testSteps");
    if (!box || !plan) return;
    box.innerHTML = "";
    const intro = $("#testIntro");
    if (intro) intro.textContent = plan.intro || "";
    const chip = $("#testChip");
    if (chip) {
      chip.textContent = `${plan.title || plan.id}｜${plan.board || "?"}／${plan.project || "?"}`;
      chip.title = (plan.intro || "");
    }
    let lastGroup = null;
    (plan.steps || []).forEach((s, i) => {
      if (s.group && s.group !== lastGroup) {
        box.appendChild(mk("div", "tgroup", s.group));
        lastGroup = s.group;
      }
      box.appendChild(renderStep(s, i + 1));
    });
    updateProgress();
  }

  function renderStep(s, n) {
    const cur = steps[s.id] || {};
    const card = mk("div", "tstep");
    card.dataset.id = s.id;
    card.dataset.v = cur.verdict || "";

    const h = mk("div", "tstep-h");
    h.appendChild(mk("span", "idx", String(n).padStart(2, "0")));
    h.appendChild(mk("b", null, s.title || s.id));
    h.appendChild(mk("span", "grow"));
    if (cur.auto) {
      const a = mk("span", "chip " + (cur.autoOk ? "led" : "amber"), cur.auto);
      h.appendChild(a);
    }
    if (s.agentVerified && s.agentVerified.note && !cur.verdict) {
      const a = mk("span", "chip led", "agent 已驗 ✓");
      a.title = s.agentVerified.note;
      h.appendChild(a);
    }
    h.appendChild(verdictChip(cur.verdict));
    card.appendChild(h);

    const watch = mk("div", "twatch");
    watch.appendChild(mk("span", "k", "👀 觀察"));
    watch.appendChild(document.createTextNode(s.watch || "（冇寫觀察重點）"));
    card.appendChild(watch);

    const cmd = mk("div", "tcmd");
    if (s.send) {
      const code = mk("code", null, `${s.send.cmd}${s.send.payload_hex ? "  " + s.send.payload_hex : ""}`);
      cmd.appendChild(code);
      const once = !!(s.send.once && cur.sentAt);
      const btn = mk("button", "btn primary t-send" + (once ? " sm" : ""),
                     once ? "已送出（一次性）" : "送出");
      btn.type = "button";
      btn.disabled = once;
      btn.title = s.send.once ? "這一步一個 boot 只可以送一次（再送有機會卡死）" : "";
      btn.addEventListener("click", () => send(s.id));
      cmd.appendChild(btn);
    } else {
      cmd.appendChild(mk("span", "sub", "（純觀察：冇指令要送）"));
    }
    card.appendChild(cmd);

    if (cur.snippet || cur.error) {
      const pre = mk("pre", "tresult");
      pre.textContent = cur.error ? `失敗：${cur.error}` : cur.snippet;
      card.appendChild(pre);
    }

    const row = mk("div", "trow");
    const mkBtn = (v, label, cls) => {
      const b = mk("button", `btn sm ${cls}${cur.verdict === v ? " on-" + v : ""}`, label);
      b.type = "button";
      b.addEventListener("click", () => setVerdict(s.id, v));
      return b;
    };
    row.appendChild(mkBtn("ok", "✓ 正常", ""));
    row.appendChild(mkBtn("bad", "✗ 異常", ""));
    row.appendChild(mkBtn("unsure", "? 唔確定", ""));
    const note = mk("input", "tnote");
    note.placeholder = "備註（邊條鏈／邊粒燈／數字／log 紅字）…";
    note.value = cur.note || "";
    note.addEventListener("input", () => {
      st(s.id).note = note.value;
      save();
    });
    row.appendChild(note);
    card.appendChild(row);
    return card;
  }

  function verdictChip(v) {
    const map = { ok: "正常", bad: "異常", unsure: "唔確定", "": "未做" };
    return mk("span", "chip tverdict " + (v || ""), map[v] || "未做");
  }

  function updateProgress() {
    const total = (plan.steps || []).length;
    const done = doneCount();
    const el = $("#testProgress");
    if (el) {
      el.textContent = `${done} / ${total}`;
      el.className = "chip" + (done === total ? " led" : "");
    }
  }

  // ── 送出 ────────────────────────────────────────────
  async function send(id) {
    const s = stepDef(id);
    if (!s || !s.send) return;
    const card = document.querySelector(`.tstep[data-id="${id}"]`);
    const btn = card ? card.querySelector(".t-send") : null;
    if (btn) { btn.disabled = true; btn.textContent = "送出中…"; }
    const t0 = performance.now();
    try {
      const j = await api("/api/cmd", {
        method: "POST",
        headers: { "Content-Type": "application/json" },
        body: JSON.stringify({
          cmd: s.send.cmd,
          payload_hex: s.send.payload_hex || "",
          expect: s.send.expect || null,
          timeout: Number(s.send.timeout) || 6,
        }),
      });
      const ms = Math.round(performance.now() - t0);
      const txt = j.json ? JSON.stringify(j.json, null, 2) : (j.hex || "（空）");
      const cur = st(id);
      cur.sentAt = nowLocal();
      cur.replyCmd = j.cmd;
      cur.replyLen = j.len;
      cur.elapsedMs = ms;
      cur.snippet = `${txt}\n\n— 回覆 ${j.cmd}、${j.len} B、${ms} ms`;
      cur.error = "";
      if (s.check && s.check.regex) {
        let hit = false;
        try { hit = new RegExp(s.check.regex).test(j.json ? JSON.stringify(j.json) : ""); } catch (_) {}
        cur.autoOk = hit;
        cur.auto = hit ? "✓ 符合預期" : "✗ 唔符合預期";
      } else {
        cur.auto = "";
        cur.autoOk = null;
      }
      save();
      render();
      logLine(`[測試] ${s.title} → ${j.cmd}（${j.len} B、${ms} ms）`, cur.autoOk === false ? "err" : "ok");
    } catch (e) {
      const cur = st(id);
      cur.sentAt = nowLocal();
      cur.error = e.message;
      cur.snippet = "";
      save();
      render();
      toast(`送出失敗：${e.message}`, "err");
    }
  }

  // ── 人手判斷 ────────────────────────────────────────
  function setVerdict(id, v) {
    const cur = st(id);
    cur.verdict = cur.verdict === v ? "" : v;   // 再按一次＝取消
    cur.verdictAt = nowLocal();
    save();
    render();
  }

  // ── 交接 ────────────────────────────────────────────
  async function finish() {
    if (!plan) return;
    const total = (plan.steps || []).length;
    const done = doneCount();
    if (done < total && !confirm(`仲有 ${total - done} 步未剔。照樣交交接？（未做會標 ⬜）`)) return;
    const list = (plan.steps || []).map((s) => {
      const c = steps[s.id] || {};
      return {
        id: s.id, title: s.title, group: s.group,
        verdict: c.verdict || "",
        note: c.note || "",
        auto: [c.auto || (s.manual ? "（純觀察）" : ""),
               (s.agentVerified && s.agentVerified.note)
                 ? "agent 已驗：" + s.agentVerified.note : ""]
          .filter(Boolean).join("；"),
        agent: (s.agentVerified && s.agentVerified.note) || "",
        sentAt: c.sentAt || "",
        replyCmd: c.replyCmd || "",
        replyLen: c.replyLen || 0,
        elapsedMs: c.elapsedMs || 0,
        error: c.error || "",
      };
    });
    const btn = $("#btnTestFinish");
    if (btn) btn.disabled = true;
    try {
      const j = await api("/api/test/report", {
        method: "POST",
        headers: { "Content-Type": "application/json" },
        body: JSON.stringify({
          plan: { id: plan.id, title: plan.title, board: plan.board, project: plan.project },
          device, startedAt, finishedAt: nowLocal(), steps: list,
        }),
      });
      const box = $("#testReport");
      if (box) {
        box.classList.remove("hidden");
        box.textContent =
          `已交接：${j.json}\n報告：${j.md}\n` +
          `正常 ${j.summary.ok}、異常 ${j.summary.bad}、唔確定 ${j.summary.unsure}、未做 ${j.summary.todo}\n\n` +
          (j.text || "");
      }
      toast("已寫交接報告");
      logLine(`[測試] 交接報告 → ${j.md}`, "ok");
    } catch (e) {
      toast(`交接失敗：${e.message}`, "err");
    } finally {
      if (btn) btn.disabled = false;
    }
  }

  // ── 入口 ────────────────────────────────────────────
  function bind() {
    if (bound) return;
    bound = true;
    const reload = $("#btnTestReload");
    if (reload) reload.addEventListener("click", () => load().catch((e) => toast(e.message, "err")));
    const fin = $("#btnTestFinish");
    if (fin) fin.addEventListener("click", finish);
    const sel = $("#testPlanFile");
    if (sel) sel.addEventListener("change", () => load(sel.value).catch((e) => toast(e.message, "err")));
  }

  function onShow() {
    bind();
    if (!plan) load().catch((e) => toast(`載入測試計劃失敗：${e.message}`, "err"));
    else { render(); updateProgress(); }
  }

  return { onShow, load, render, send, setVerdict, finish };
})();
