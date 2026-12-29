"""前端：Build 卡／8×8 燈泡模擬器／Show 全流程的 id 同模組載入次序。

server 側 pytest 只驗 API；拆檔之後最容易出錯的是「index.html 漏載模組」或
「JS 引用唔存在的 id」——瀏覽器只會靜靜 `null`。呢度用靜態掃描鎖住：

1. index.html 有新卡的全部 id（Build 卡、modeMatrix／modeWhite、flow 按鈕）；
2. `61-build.js` 有載入，而且喺 `60-flash.js` 之後、`96-mode.js` 之前；
3. white mix 預設 80、range 0..100；`96-mode.js` 有 drawMatrix／0xF06B；
4. `61-build.js` 用 `/api/build`、`/api/build/info`、`/api/build/artifact`；
5. `75-shell.js` 入 flash／mode 頁有 hook（入頁讀 info／重畫 matrix）。
"""
import re
from pathlib import Path

import pytest

BASE = Path(__file__).resolve().parents[1]
STATIC = BASE / "static"
JS = STATIC / "js"

BUILD_IDS = [
    "buildCard", "buildBoard", "buildProject", "buildTests", "buildFresh",
    "btnBuild", "btnBuildReload", "btnBuildOta", "buildState",
    "buildLog", "buildArtifact", "buildIdf",
]
MATRIX_IDS = [
    "modeMatrix", "modeWhite", "modeWhiteVal", "modeGlow",
    "btnModeRead", "modeFrameInfo", "btnModeMatrixZero",
]
FLOW_IDS = [
    "showFlowCard", "flowState", "flowLog", "btnFlowLoad", "btnFlowPreview",
    "btnFlowBuild", "btnFlowOta", "btnFlowRead", "btnFlowReset",
]
GUIDED_FLOW_IDS = [
    "flashModeCard", "flowModeState", "btnFlowModeFlash", "btnFlowModeBuild",
    "flowModeHint", "flowBuild", "flowFlash", "flashSourceCard",
    "flashSourceState", "flashSourceHint", "flashBoard", "flashProject",
    "flashArtifactSelect", "btnFlashUseArtifact", "fwUploadCard",
    "flashProjectFlagsRow", "flashFlagTft", "flashFlagLvgl", "flashFlagPlayer",
    "flashFlagWifi", "flashFlagPixel",
    "flashFlagsHint",
    "flashMethodCard", "btnMethodOta", "btnMethodEsp", "btnMethodBrowser",
    "flashMethodState", "flashMethodHint", "flashOtaPanel", "espCard",
    "btnFullFlash", "fullUpdateHint", "otaRetryHint",
    "fullProgressWrap", "fullProgress", "fullResult",
    "newBoardCard", "newBoardState", "newBoardTemplate", "newBoardName",
    "btnBoardCreate", "newBoardHint",
    "structKind", "structState", "structTasks", "structTaskRows", "structTasksHint",
    "structWifi", "structWifiEnable", "structWifiMode", "structWifiSsid",
    "structWifiPw", "structWifiTimeout", "structWifiHint",
    "structHw", "structHwSections", "structHwWarn", "structHwHint",
    "btnStructSave", "structHint",
    "projTft", "projLvgl", "projPlayer", "projPixel", "projWifi",
]
FIRMWARE_LAYOUT_IDS = [
    "buildSteps", "buildRunCard", "newProjectCard",
    "btnToggleNewBoard", "btnToggleNewProject",
    "projTabs", "projTabBtnFeatures", "projTabBtnStructured", "projTabBtnRaw",
    "projPaneFeatures", "projPaneStructured", "projPaneRaw",
    "projFlagSyncHint",
]


def html() -> str:
    return (STATIC / "index.html").read_text(encoding="utf-8")


def js(name: str) -> str:
    return (JS / name).read_text(encoding="utf-8")


def script_srcs() -> list[str]:
    return re.findall(r'<script src="/static/js/([^"?]+)', html())


# ── id 存在 ────────────────────────────────────────────

@pytest.mark.parametrize("ident", BUILD_IDS + MATRIX_IDS + FLOW_IDS + GUIDED_FLOW_IDS
                         + FIRMWARE_LAYOUT_IDS)
def test_new_card_ids_exist_in_index(ident):
    assert re.search(rf'\bid="{ident}"', html()), f"index.html 缺 #{ident}"


def test_id_list_has_no_duplicates():
    page = html()
    for ident in BUILD_IDS + MATRIX_IDS + FLOW_IDS + GUIDED_FLOW_IDS + FIRMWARE_LAYOUT_IDS:
        assert page.count(f'id="{ident}"') == 1, f"#{ident} 重複"


def test_guided_flow_defaults_to_flash_and_build_hidden():
    page = html()
    assert '<div id="flowFlash" class="flow-group">' in page
    assert '<div id="flowBuild" class="flow-group hidden">' in page
    flash_btn = page.split('id="btnFlowModeFlash"', 1)[1].split(">", 1)[0]
    build_btn = page.split('id="btnFlowModeBuild"', 1)[1].split(">", 1)[0]
    assert 'aria-pressed="true"' in flash_btn
    assert 'aria-pressed="false"' in build_btn
    assert "63-flow.js" in script_srcs()
    assert script_srcs().index("63-flow.js") > script_srcs().index("61-build.js")
    assert "64-board.js" in script_srcs()
    assert script_srcs().index("64-board.js") > script_srcs().index("63-flow.js")


def test_method_toggle_moves_primary_highlight():
    """btnMethodOta 初時有 .primary（綠色）；切 method 一定要一齊 toggle primary，
    否則綠色一直留喺 OTA，其他 active 掣又冇 primary 樣式。"""
    text = js("63-flow.js")
    assert 'btn.classList.toggle("active", on)' in text
    assert 'btn.classList.toggle("primary", on)' in text


def test_ota_retry_and_full_update_are_wired():
    """OTA 中斷自動 ABORT／APPLY 後自動重連，以及完整更新掣要有 JS 接線。"""
    conn = js("10-connection.js")
    flash_js = js("60-flash.js")
    shell = js("75-shell.js")
    assert "state.lastPort" in conn
    assert "waitForReconnect" in conn
    assert "OTA_ABORT" in (BASE / "ota.py").read_text(encoding="utf-8")
    assert 'btnFullFlash' in flash_js
    assert "/api/flash/full?" in flash_js
    assert 'fullBtn.onclick = startFullFlash' in shell
    assert "waitForReconnect(otaPort" in flash_js


def test_build_card_is_in_flash_view():
    page = html()
    flash = page.split('<section class="view" data-view="flash">', 1)[1]
    flash = flash.split("</section>", 1)[0]
    assert 'id="buildCard"' in flash
    assert "make.py build" in flash


def test_matrix_card_is_in_mode_view():
    page = html()
    mode = page.split('<section class="view" data-view="mode">', 1)[1]
    mode = mode.split('<section class="view" data-view="wave">', 1)[0]
    assert 'id="modeMatrix"' in mode
    assert 'id="modeWhite"' in mode
    assert 'id="showFlowCard"' in mode
    # 1D strip 保留
    assert 'id="modeStrip"' in mode


# ── 元素屬性 ───────────────────────────────────────────

def test_mode_white_is_range_0_to_100_default_80():
    page = html()
    match = re.search(r'<input[^>]*id="modeWhite"[^>]*>', page)
    assert match, "搵唔到 #modeWhite"
    tag = match.group(0)
    assert 'type="range"' in tag
    assert 'min="0"' in tag
    assert 'max="100"' in tag
    assert 'value="80"' in tag


def test_mode_matrix_is_canvas_and_white_default_label_80():
    page = html()
    match = re.search(r'<canvas[^>]*id="modeMatrix"[^>]*>', page)
    assert match, "搵唔到 canvas#modeMatrix"
    assert '<span id="modeWhiteVal">80</span>' in page


def test_flow_buttons_cover_full_pipeline():
    page = html()
    mode = page.split('<section class="view" data-view="mode">', 1)[1]
    for word in ("載入 /pixel", "預覽 8×8", "Build", "OTA", "讀 device frame"):
        assert word in mode, f"全流程卡缺「{word}」"


# ── 模組載入次序 ───────────────────────────────────────

def test_build_module_loaded_in_order():
    srcs = script_srcs()
    assert "60-flash.js" in srcs and "61-build.js" in srcs and "96-mode.js" in srcs
    assert srcs.index("61-build.js") == srcs.index("60-flash.js") + 1, \
        "61-build.js 要緊接 60-flash.js 載入"
    assert srcs.index("61-build.js") < srcs.index("96-mode.js"), \
        "96-mode.js 用 BuildApi，所以 61-build.js 要先載入"


def test_new_modules_declare_strict_mode():
    for name in ("61-build.js", "96-mode.js"):
        assert '"use strict";' in js(name)


# ── JS 內容 ────────────────────────────────────────────

def test_build_module_calls_build_api():
    text = js("61-build.js")
    for token in ('"/api/build/info"', '"/api/build/start"', '"/api/build/job?since=',
                  '"/api/build/artifact',
                  '"/api/firmware?', "BuildApi"):
        assert token in text, f"61-build.js 缺 {token}"
    assert "method: \"POST\"" in text
    assert "buildProgressWrap" in text and "buildProgressText" in text


def test_chip_height_not_clipped_by_led_dot_rule():
    """全域 .led 係 8px 圓點；chip led 共用 class 會被鎖 8px 高，20px 字會溢出。
    .chip 一定要 height:auto 蓋返。"""
    block = html().split(".chip {", 1)[1].split("}", 1)[0]
    assert "height: auto" in block


def test_mode_module_has_matrix_white_and_device_frame():
    text = js("96-mode.js")
    assert "function drawMatrix" in text
    assert "0xF06B" in text and "0xF06C" in text
    assert "applyWhite" in text
    # 任務指定的公式：out*(100-w)/100 + 255*w/100
    assert "* (100 - w) / 100 + 255 * w / 100" in text
    assert "modeMatrix" in text
    assert "btnModeRead" in text
    # 全流程用新 Build API／現有 firmware endpoint
    assert "BuildApi.build" in text
    assert "BuildApi.ota" in text


def test_mode_module_blank_state_gain_and_white_from_file():
    text = js("96-mode.js")
    # 未載入 mode 時必須畫黑，不能把 white mix 後的黑畫成白。
    assert "blankFrame" in text and "if (!S.cur) { return blankFrame(); }" in text
    # mode 的 white 要同步 slider（breathe=0），不要沿用上一個 mode／HTML 預設 80。
    assert "S.cur.white" in text and "whiteEl.value" in text
    # 低亮度預覽增益，且 UI 有清楚標示。
    assert "modeGain" in text and "顯示×8" in text
    # reload 指令
    assert "0xF06F" in text and "0xF070" in text


def test_pipeline_stats_card_and_commands():
    page = html()
    mode = page.split('<section class="view" data-view="mode">', 1)[1]
    for token in ("pipeStatsCard", "btnPipeStats", "btnPipeBurn", "pipeStats"):
        assert token in mode, f"三任務計時卡缺 {token}"
    js_text = js("96-mode.js")
    for token in ("0xF071", "0xF072", "0xF073", "0xF074", "0xF075", "0xF076"):
        assert token in js_text, f"96-mode.js 缺 {token}"


def test_shell_hooks_build_and_mode_views():
    text = js("75-shell.js")
    assert "BuildApi.loadInfo" in text
    assert "ModeSim.onShow" in text


# ── 2026-12-28：結構化 project 設定／燒錄頁 project flags／build → flash ──

def test_struct_config_module_loaded_after_catalog():
    srcs = script_srcs()
    assert "62-config.js" in srcs
    assert srcs.index("62-config.js") == srcs.index("62-catalog.js") + 1
    assert srcs.index("62-config.js") < srcs.index("63-flow.js")
    text = js("62-config.js")
    assert "ProjectConfigUI" in text
    assert "/api/build/catalog/project/file" in text
    assert "saveStructured" in text
    # 結構化表單寫入前後都經既有 project/file API（server 再做 validation）
    assert 'path: rel' in text
    for token in ("structTaskRows", "structWifiEnable", "structHwSections",
                  "structHint", "structKind"):
        assert token in text, f"62-config.js 缺 {token}"


def test_flash_page_shows_project_compile_flags():
    page = html()
    assert 'id="flashProjectFlagsRow"' in page
    for word in ("TFT", "LVGL", "player", "WiFi", "pixel"):
        assert word in page
    text = js("63-flow.js")
    assert "/api/build/catalog/project?board=" in text
    assert "refreshProjectFlags" in text
    for token in ("flashFlagTft", "flashFlagLvgl", "flashFlagPlayer",
                  "flashFlagWifi", "flashFlagPixel"):
        assert token in text, f"63-flow.js 缺 {token}"


def test_project_flag_form_separates_tft_lvgl_player_and_legacy_display():
    page = html()
    for ident in ("projTft", "projLvgl", "projPlayer", "projPixel", "projWifi"):
        assert f'id="{ident}"' in page
    # 新 project 唔再重複一組 flags：flags 只由 Step 2 改所選 project
    for ident in ("newProjTft", "newProjLvgl", "newProjPlayer",
                  "newProjPixel", "newProjWifi"):
        assert f'id="{ident}"' not in page
    assert 'id="projDisplay"' not in page and 'id="newProjDisplay"' not in page
    cat = js("62-catalog.js")
    assert "effectiveFlags" in cat and 'pj.display' in cat
    assert "lvgl／player 要 tft=true" in cat
    flow = js("63-flow.js")
    assert 'pj.display' in flow and "flashFlagTft" in flow and "flashFlagPlayer" in flow


def test_new_project_is_clone_only_and_hands_off_to_step2():
    """UX：Step 2 係唯一改 flags 嘅地方；「新增 project」只負責命名＋揀模板複製，
    建立後自動收起、跳去 Step 2 功能開關。"""
    page = html()
    card = page.split('id="newProjectCard"', 1)[1].split('id="projCatalogCard"', 1)[0]
    for ident in ("newProjName", "newProjTemplate", "btnProjCreate", "newProjHint"):
        assert f'id="{ident}"' in card
    for ident in ("newProjTft", "newProjLvgl", "newProjPlayer",
                  "newProjPixel", "newProjWifi"):
        assert f'id="{ident}"' not in card
    assert "建立後會自動揀選" in card and "Step 2" in card
    cat = js("62-catalog.js")
    body = cat[cat.index("async function createProject"):cat.index("function setProjTab")]
    for token in ("newProjTft", "newProjLvgl", "newProjPlayer",
                  "newProjPixel", "newProjWifi", "fields"):
        assert token not in body, f"createProject 唔應該再讀／送 {token}"
    assert "board: d.board.name, name, template, confirm: true" in body
    assert 'setProjTab("features")' in body
    assert "btnToggleNewProject" in body
    assert "只改所選 project" in cat


def test_flag_save_syncs_tasks_ui_and_reloads_structured_tab():
    """儲存 flags 後 UI 收到 taskSync；hint 講聯動結果，並通知結構化分頁 reload tasks。"""
    page = html()
    assert 'id="projFlagSyncHint"' in page
    assert "render_task 跟 tft 或 pixel" in page
    cat = js("62-catalog.js")
    assert "taskSync" in cat
    assert 'detail: { path: "data/config/tasks.json", changes: sync }' in cat
    assert "tasks.json 已聯動" in cat


def test_build_success_auto_transfers_to_flash_and_preselects_artifact():
    build = js("61-build.js")
    flow = js("63-flow.js")
    assert 'new CustomEvent("espwm:build-done"' in build
    assert 'addEventListener("espwm:build-done"' in flow
    assert "onBuildDone" in flow and "useFlashArtifact" in flow
    assert 'setMode("flash")' in flow


def test_build_flow_has_clear_steps_and_contextual_manage_panels():
    """固件建立頁分 Step 1／2／3；新增版型／project 收入 Step 1 的展開面板，
    唔再同 Build／Project 設定互相重疊。"""
    page = html()
    flash = page.split('<section class="view" data-view="flash">', 1)[1].split("</section>", 1)[0]
    for word in ("Step 1 · 版型與 Project", "Step 2 · Project 設定", "Step 3 · Build 與結果"):
        assert word in flash, f"缺步驟標題 {word}"
    assert 'class="flow-steps"' in flash
    assert 'id="newBoardCard"' in flash and 'class="card manage-card hidden" id="newBoardCard"' in flash
    assert 'class="card manage-card hidden" id="newProjectCard"' in flash
    assert 'id="btnToggleNewBoard"' in flash and 'id="btnToggleNewProject"' in flash
    # Build 動作喺 Step 3 卡入面；Step 1 卡唔再塞 Build log
    run = flash.split('id="buildRunCard"', 1)[1]
    for ident in ("btnBuild", "btnBuildOta", "buildState", "buildLog"):
        assert f'id="{ident}"' in run, f"Step 3 卡缺 #{ident}"
    build = flash.split('id="buildCard"', 1)[1].split('id="newBoardCard"', 1)[0]
    assert 'id="btnBuild"' not in build and 'id="buildLog"' not in build
    # 產物 chip 要寫明「產物」而唔係一個無標籤嘅「—」；太長用 ellipsis
    assert 'class="chip build-artifact"' in run and '產物：未建置' in run
    assert '.chip.build-artifact' in page
    jsb = js("61-build.js")
    assert "toggleManage" in jsb and 'aria-expanded' in jsb
    assert "prefers-reduced-motion" in jsb
    assert "accordion" in jsb


def test_project_settings_use_tabs_and_move_new_project_out():
    page = html()
    card = page.split('id="projCatalogCard"', 1)[1].split('id="buildRunCard"', 1)[0]
    for ident in ("projTabs", "projTabBtnFeatures", "projTabBtnStructured",
                  "projTabBtnRaw", "projPaneFeatures", "projPaneStructured",
                  "projPaneRaw"):
        assert f'id="{ident}"' in card
    assert 'role="tablist"' in card and 'role="tabpanel"' in card
    # 新增 project 已經搬去 Step 1 後面的管理面板，唔再塞喺 Project 設定底下
    assert 'id="newProjName"' not in card
    assert 'id="newProjName"' in page.split('id="newProjectCard"', 1)[1]
    cat = js("62-catalog.js")
    assert "setProjTab" in cat and 'aria-selected' in cat
    assert 'data-proj-tab' in card and 'dataset.projTab' in cat


def test_seed_is_automatic_and_not_user_input():
    """seed manifest 由 data/config 自動推導；唔再叫用家逐層填。"""
    page = html()
    card = page.split('id="projCatalogCard"', 1)[1].split('id="buildRunCard"', 1)[0]
    assert 'id="projSeed"' not in page
    assert "seed（逗號" not in page
    assert 'id="projSeedAutoHint"' in card and "自動帶入" in card
    cat = js("62-catalog.js")
    assert "projSeed" not in cat
    assert "seed:" not in cat


def test_catalog_raw_save_notifies_structured_editor_and_sync_event():
    cat = js("62-catalog.js")
    flow = js("61-build.js")
    cfg = js("62-config.js")
    assert 'new CustomEvent("espwm:project-file-saved"' in cat
    assert 'addEventListener("espwm:project-file-saved"' in cfg
    assert 'new CustomEvent("espwm:catalog-synced")' in flow
    assert 'addEventListener("espwm:catalog-synced"' in cfg
