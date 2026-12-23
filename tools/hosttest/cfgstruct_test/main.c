// config 型別化（struct = schema）的 host 測試。
//
// 不需要板子、不需要 IDF：真的 cJSON ＋ 真的 nc_cfg_load.c，
// 只把 esp_log 與 esp_err 換成 stdout。
//
// 驗的是「格式的規則」而不是檔案系統：
//   缺欄位 → 預設、型別錯／超範圍 → 預設、未知鍵 → 計數、version 不符 → 整層預設、
//   陣列上限、chunk > slot_size 的夾法、tasks 的 has_level。
#include <stdio.h>
#include <string.h>

#include "cJSON.h"
#include "nc_cfg.h"

static int fails;
static int checks;

static void ok(const char *name, bool cond)
{
    checks++;
    if (!cond) {
        printf("  FAIL %s\n", name);
        fails++;
    } else {
        printf("  PASS %s\n", name);
    }
}

// 解析一段 JSON 並填 system；回傳 stat（root 為 NULL 就是「缺檔」）
static nc_cfg_stat_t parse_sys(const char *json, nc_system_cfg_t *out)
{
    nc_cfg_stat_t st;
    cJSON *root = (json != NULL) ? cJSON_Parse(json) : NULL;
    (void)nc_cfg_apply_system(root, out, &st);
    if (root != NULL) {
        cJSON_Delete(root);
    }
    return st;
}

static nc_cfg_stat_t parse_tasks(const char *json, nc_tasks_cfg_t *out)
{
    nc_cfg_stat_t st;
    cJSON *root = (json != NULL) ? cJSON_Parse(json) : NULL;
    (void)nc_cfg_apply_tasks(root, out, &st);
    if (root != NULL) {
        cJSON_Delete(root);
    }
    return st;
}

// 解析一段 JSON 並填 hardware；回傳 stat
static nc_cfg_stat_t parse_hw(const char *json, nc_hardware_cfg_t *out)
{
    nc_cfg_stat_t st;
    cJSON *root = (json != NULL) ? cJSON_Parse(json) : NULL;
    (void)nc_cfg_apply_hardware(root, out, &st);
    if (root != NULL) {
        cJSON_Delete(root);
    }
    return st;
}

// 解析一段 JSON 並填 devices（driver.json）；回傳 stat
static nc_cfg_stat_t parse_dev(const char *json, nc_devices_cfg_t *out)
{
    nc_cfg_stat_t st;
    cJSON *root = (json != NULL) ? cJSON_Parse(json) : NULL;
    (void)nc_cfg_apply_devices(root, out, &st);
    if (root != NULL) {
        cJSON_Delete(root);
    }
    return st;
}

// 解析一段 JSON 並填 resources（外部任務資源表）；回傳 stat
static nc_cfg_stat_t parse_res(const char *json, nc_resources_cfg_t *out)
{
    nc_cfg_stat_t st;
    cJSON *root = (json != NULL) ? cJSON_Parse(json) : NULL;
    (void)nc_cfg_apply_resources(root, out, &st);
    if (root != NULL) {
        cJSON_Delete(root);
    }
    return st;
}

// list 段（PIN／PWM／UART／SDIO／SPI／I80）的語義：**有寫 list 就以 JSON 為準**。
// 2026-11-29：Control-Panel-F 第一次 enable PIN 段，發現 apply_pin 在 enable=1 時
// append 落 generated 預設（同一支腳 claim 兩次、GPIO conflict）；呢度把「解析數量
// == JSON list 數量」變成 host 測試，四段一齊擋。
static int count_list(const cJSON *sec, bool need_int_gpio, bool need_gpio_obj)
{
    const cJSON *list = cJSON_GetObjectItemCaseSensitive(sec, "list");
    if (!cJSON_IsArray(list)) {
        return 0;
    }
    int n = 0;
    const cJSON *it = NULL;
    cJSON_ArrayForEach(it, list) {
        const cJSON *g = cJSON_GetObjectItemCaseSensitive(it, "GPIO");
        if (need_int_gpio && !cJSON_IsNumber(g)) {
            continue;                       // PIN／PWM：GPIO 要係數字
        }
        if (need_gpio_obj && !cJSON_IsObject(g)) {
            continue;                       // UART：GPIO 要係物件
        }
        n++;
    }
    return n;
}

static void check_hw_list(const cJSON *root, const char *name, int got,
                          bool need_int_gpio, bool need_gpio_obj)
{
    const cJSON *sec = cJSON_GetObjectItemCaseSensitive(root, name);
    const cJSON *en = cJSON_IsObject(sec)
                          ? cJSON_GetObjectItemCaseSensitive(sec, "enable") : NULL;
    // wiring.json 寫 "enable": 1／0（數字），project 預置才係 true／false。
    const bool enabled = cJSON_IsTrue(en) || (cJSON_IsNumber(en) && en->valuedouble != 0);
    int want = 0;
    if (enabled) {
        want = count_list(sec, need_int_gpio, need_gpio_obj);
    }
    char msg[96];
    snprintf(msg, sizeof(msg), "%s list 數量 == JSON（%d）", name, want);
    ok(msg, got == want);
}

// 真的出廠 hardware.json：零 invalid／零 unknown，ETH 的 enable 要符合預期。
static void check_preset_hw(const char *path, int expect_eth)
{
    printf("  —— 預置 %s\n", path);
    FILE *f = fopen(path, "rb");
    ok("開得到", f != NULL);
    if (f == NULL) {
        return;
    }
    static char buf[64 * 1024];
    const size_t n = fread(buf, 1, sizeof(buf) - 1, f);
    fclose(f);
    buf[n] = '\0';
    cJSON *root = cJSON_Parse(buf);
    ok("合法 JSON", root != NULL);
    if (root == NULL) {
        return;
    }
    nc_hardware_cfg_t hw;
    nc_cfg_stat_t ps;
    (void)nc_cfg_apply_hardware(root, &hw, &ps);
    ok("零 invalid", ps.invalid == 0);
    ok("零 unknown", ps.unknown == 0);
    ok("ETH 段有寫（present）", hw.eth.present);
    ok("ETH enable 符合預期", hw.eth.enable == (expect_eth != 0));
    if (hw.eth.enable) {
        ok("啟用時腳位齊", hw.eth.mdc >= 0 && hw.eth.mdio >= 0 && hw.eth.ref_clk >= 0);
    }
    ok("phy_type 非空", hw.eth.phy_type != NC_CFG_PHY_UNKNOWN);
    check_hw_list(root, "PIN", hw.n_pin, true, false);
    check_hw_list(root, "PWM", hw.n_pwm, true, false);
    check_hw_list(root, "UART", hw.n_uart, false, true);
    check_hw_list(root, "SDIO", hw.n_sdio, false, false);
    check_hw_list(root, "SPI", hw.n_spi, false, false);
    check_hw_list(root, "I2C", hw.n_i2c, false, true);
    check_hw_list(root, "I80", hw.n_i80, false, false);
    check_hw_list(root, "RMT", hw.n_rmt, false, false);
    cJSON_Delete(root);
}

// UART 反相／open-drain／loopback（2026-11-30）：用家以前唔寫呢三個 key，
// parser 要認得、預設要係 0；寫錯就成條線唔通，所以 host 測試要釘住。
static void check_uart_invert(void)
{
    printf("  —— UART invert／open_drain／loopback\n");
    const char *json =
        "{\"UART\":{\"enable\":1,\"list\":[{"
        "\"id\":0,\"baudrate\":921600,\"GPIO\":{\"tx\":1,\"rx\":2},"
        "\"invert_tx\":1,\"invert_rx\":0,\"open_drain\":1,\"loopback\":1}]}}";
    nc_hardware_cfg_t hw;
    nc_cfg_stat_t st = parse_hw(json, &hw);
    ok("1 條 UART", hw.n_uart == 1);
    ok("零 invalid", st.invalid == 0);
    if (hw.n_uart < 1) {
        return;
    }
    const nc_uart_cfg_t *u = &hw.uart[0];
    ok("baudrate 921600", u->baud == 921600);
    ok("invert_tx=1", u->invert_tx);
    ok("invert_rx=0", !u->invert_rx);
    ok("open_drain=1", u->open_drain);
    ok("loopback=1", u->loopback);

    const char *json2 =
        "{\"UART\":{\"enable\":1,\"list\":[{\"id\":0,"
        "\"GPIO\":{\"tx\":1,\"rx\":2}}]}}";
    nc_hardware_cfg_t hw2;
    (void)parse_hw(json2, &hw2);
    ok("冇寫就係預設 0（invert/open_drain）",
       hw2.n_uart == 1 && !hw2.uart[0].invert_tx && !hw2.uart[0].invert_rx &&
       !hw2.uart[0].open_drain && !hw2.uart[0].loopback);
    ok("冇寫 baudrate → 9600（真正預設；通常會寫 115200）", hw2.n_uart == 1 && hw2.uart[0].baud == 9600);
}

// 真的出廠 resources.json（project preset）：零 invalid／零 unknown，_comment 要認得。
// 目前每個 project 都是空表（pixel provider 未存在前留空，見 handoff 2026-11-17）。
static void check_preset_res(const char *path)
{
    printf("  —— 預置 %s\n", path);
    FILE *f = fopen(path, "rb");
    ok("開得到", f != NULL);
    if (f == NULL) {
        return;
    }
    static char buf[64 * 1024];
    const size_t n = fread(buf, 1, sizeof(buf) - 1, f);
    fclose(f);
    buf[n] = '\0';
    cJSON *root = cJSON_Parse(buf);
    ok("合法 JSON", root != NULL);
    if (root == NULL) {
        return;
    }
    nc_resources_cfg_t res;
    nc_cfg_stat_t ps;
    (void)nc_cfg_apply_resources(root, &res, &ps);
    ok("零 invalid", ps.invalid == 0);
    ok("零 unknown（_comment 要認得）", ps.unknown == 0);
    ok("空表（等 pixel 出現才填 provider）", res.n_res == 0);
    cJSON_Delete(root);
}

static const nc_link_cfg_t *link(const nc_system_cfg_t *s, const char *name)
{
    for (uint8_t i = 0; i < s->n_links; i++) {
        if (strcmp(s->links[i].name, name) == 0) {
            return &s->links[i];
        }
    }
    return NULL;
}

static const nc_route_cfg_t *route(const nc_system_cfg_t *s, const char *in)
{
    for (uint8_t i = 0; i < s->n_routes; i++) {
        if (strcmp(s->routes[i].in, in) == 0) {
            return &s->routes[i];
        }
    }
    return NULL;
}

int main(void)
{
    check_uart_invert();
    nc_system_cfg_t sys;
    nc_cfg_stat_t st;

    printf("[1] 缺檔（root=NULL）→ 全部用最基礎的形狀\n");
    st = parse_sys(NULL, &sys);
    ok("missing=1", st.missing == 1);
    ok("2 條預設 link（cdc0／uart0）", sys.n_links == 2);
    ok("cdc0 是 cdc kind", sys.links[0].kind == NC_LINK_CDC);
    ok("5 列預設 route（nctx/outbound/cdc0/uart0/ESPNOW）", sys.n_routes == 5);
    ok("cID 空", sys.cid[0] == '\0');
    ok("frame_interval_ms=20", sys.frame_interval_ms == 20);

    printf("[2] 正常 config\n");
    st = parse_sys(
        "{"
        "\"version\":1,\"cID\":\"A57C\",\"frame_interval_ms\":33,\"num_pixels\":676,"
        "\"nc4\":{"
        "  \"links\":["
        "    {\"name\":\"CDC\",\"kind\":\"cdc\",\"enable\":1},"
        "    {\"name\":\"UART\",\"kind\":\"uart\",\"enable\":0,"
        "     \"cfg\":{\"rx\":{\"region\":2048,\"chunk\":256,\"budget\":4,"
        "                     \"slots\":8,\"slot_size\":512}}}"
        "  ],"
        "  \"routes\":["
        "    {\"in\":\"nctx\",\"out\":[\"decode0\"]},"
        "    {\"in\":\"UART\",\"out\":[\"decode1\",\"TCP\"]},"
        "    {\"in\":\"outbound\",\"out\":[]}"
        "  ]"
        "}}",
        &sys);
    ok("2 條 link", sys.n_links == 2);
    ok("cID=A57C", strcmp(sys.cid, "A57C") == 0);
    ok("frame=33", sys.frame_interval_ms == 33);
    ok("num_pixels=676", sys.num_pixels == 676);
    const nc_link_cfg_t *l = link(&sys, "UART");
    ok("UART 存在", l != NULL);
    ok("UART enable=0", l != NULL && !l->enable);
    ok("UART rx.region=2048", l != NULL && l->rx.region == 2048);
    ok("UART rx.chunk=256", l != NULL && l->rx.chunk == 256);
    ok("UART rx.budget=4", l != NULL && l->rx.budget == 4);
    ok("UART rx.slots=8", l != NULL && l->rx.slots == 8);
    ok("UART rx.slot_size=512", l != NULL && l->rx.slot_size == 512);
    ok("UART rx_mask 五項齊", l != NULL && l->rx_mask == 0x1Fu);
    ok("3 列 route", sys.n_routes == 3);
    ok("UART 有 2 個 out", sys.routes[1].n_out == 2);
    ok("out[1]=TCP", strcmp(sys.routes[1].out[1], "TCP") == 0);
    ok("無 invalid", st.invalid == 0);

    printf("[3] chunk 大過 slot_size → 夾到一格\n");
    st = parse_sys(
        "{\"version\":1,\"nc4\":{\"links\":["
        "{\"name\":\"UART\",\"kind\":\"uart\",\"cfg\":{\"rx\":{\"chunk\":900,\"slot_size\":256}}}]}}",
        &sys);
    l = link(&sys, "UART");
    ok("chunk 夾到 256", l != NULL && l->rx.chunk == 256);

    printf("[4] 超範圍 → 用預設，且 rx_mask 唔可以話「生效」\n");
    st = parse_sys(
        "{\"version\":1,\"nc4\":{\"links\":["
        "{\"name\":\"UART\",\"kind\":\"uart\",\"cfg\":{\"rx\":{\"region\":999999}}}]}}",
        &sys);
    l = link(&sys, "UART");
    ok("region 回到 UART 預設 1024", l != NULL && l->rx.region == 1024);
    ok("REGION 位冇 set", l != NULL && (l->rx_mask & NC_CFG_RX_REGION) == 0);
    ok("invalid>0", st.invalid > 0);

    printf("[5] 型別錯（enable 不是 bool/0-1）→ 預設 true\n");
    st = parse_sys(
        "{\"version\":1,\"nc4\":{\"links\":[{\"name\":\"CDC\",\"kind\":\"cdc\",\"enable\":\"yes\"}]}}",
        &sys);
    l = link(&sys, "CDC");
    ok("enable 回到 true", l != NULL && l->enable);
    ok("invalid>0", st.invalid > 0);

    printf("[6] 未知鍵 → 只計數，不影響解析\n");
    st = parse_sys(
        "{\"version\":1,\"unknown_top\":1,"
        "\"nc4\":{\"links\":[{\"name\":\"CDC\",\"kind\":\"cdc\",\"weird\":2}],"
        "\"routes\":[{\"in\":\"CDC\",\"out\":[\"decode0\"]}]}}",
        &sys);
    ok("unknown>0", st.unknown > 0);
    ok("仍然解析到 link", sys.n_links == 1);

    printf("[7] 線名太長 → 跳過該條（不截斷）\n");
    st = parse_sys(
        "{\"version\":1,\"nc4\":{\"links\":["
        "{\"name\":\"A-VERY-LONG-LINK-NAME\",\"kind\":\"cdc\"}]}}",
        &sys);
    ok("n_links=0", sys.n_links == 0);
    ok("invalid>0", st.invalid > 0);

    printf("[8] version 不符 → 整層用預設（但仍然成功）\n");
    st = parse_sys(
        "{\"version\":2,\"nc4\":{\"links\":[{\"name\":\"CDC\",\"kind\":\"cdc\"}]}}",
        &sys);
    ok("bad_version=1", st.bad_version == 1);
    ok("回到 2 條預設 link", sys.n_links == 2);

    printf("[9] links[] 空陣列 = 用戶明示全部關閉\n");
    st = parse_sys("{\"version\":1,\"nc4\":{\"links\":[]}}", &sys);
    ok("n_links=0", sys.n_links == 0);
    ok("不是 missing", st.missing == 0);

    printf("[10] 超過上限 → 只收上限數，超出的記 invalid\n");
    st = parse_sys(
        "{\"version\":1,\"nc4\":{\"links\":["
        "{\"name\":\"L0\",\"kind\":\"tcp\"},{\"name\":\"L1\",\"kind\":\"tcp\"},"
        "{\"name\":\"L2\",\"kind\":\"tcp\"},{\"name\":\"L3\",\"kind\":\"tcp\"},"
        "{\"name\":\"L4\",\"kind\":\"tcp\"},{\"name\":\"L5\",\"kind\":\"tcp\"},"
        "{\"name\":\"L6\",\"kind\":\"tcp\"},{\"name\":\"L7\",\"kind\":\"tcp\"},"
        "{\"name\":\"L8\",\"kind\":\"tcp\"}]}}",
        &sys);
    ok("只收 8 條", sys.n_links == 8);
    ok("invalid>0", st.invalid > 0);

    printf("[11] routes 的 out 超過 4 個 → 只收 4 個\n");
    st = parse_sys(
        "{\"version\":1,\"nc4\":{\"routes\":["
        "{\"in\":\"CDC\",\"out\":[\"decode0\",\"decode1\",\"TCP\",\"WS\",\"UDP\"]}]}}",
        &sys);
    ok("n_out=4", sys.routes[0].n_out == 4);
    ok("invalid>0", st.invalid > 0);

    printf("[12] kind 冇寫 → 由名字推\n");
    st = parse_sys(
        "{\"version\":1,\"nc4\":{\"links\":[{\"name\":\"UART\"}]}}", &sys);
    l = link(&sys, "UART");
    ok("推定 uart", l != NULL && l->kind == NC_LINK_UART);
    ok("rx 用 uart 預設 1024", l != NULL && l->rx.region == 1024);

    printf("[12b] canonical link：kind + iface 分開、rx 直接在 link 下面\n");
    st = parse_sys(
        "{\"version\":1,\"nc4\":{\"links\":["
        "{\"kind\":\"tcp\",\"iface\":\"eth\",\"index\":1,\"port\":6000,"
        " \"rx\":{\"region\":4096,\"chunk\":1024}}]}}",
        &sys);
    l = link(&sys, "eth_tcp1");
    ok("冇 name → 由 iface+kind+index 生成 eth_tcp1", l != NULL);
    ok("iface=eth", l != NULL && l->iface == NC_CFG_IFACE_ETH);
    ok("managed=1", l != NULL && l->managed);
    ok("port=6000", l != NULL && l->port == 6000);
    ok("rx 在 link 下面生效", l != NULL && l->rx.region == 4096 &&
                             l->rx.chunk == 1024);

    printf("[12c] 舊 composite kind 仍然接受\n");
    st = parse_sys(
        "{\"version\":1,\"nc4\":{\"links\":["
        "{\"kind\":\"eth_tcp\",\"index\":2,\"port\":8080}]}}", &sys);
    l = link(&sys, "eth_tcp2");
    ok("eth_tcp 生成 eth_tcp2", l != NULL);
    ok("iface=eth", l != NULL && l->iface == NC_CFG_IFACE_ETH);

    printf("[13] tasks：has_level 要分得出「冇寫」與「寫 0」\n");
    nc_tasks_cfg_t tasks;
    nc_cfg_stat_t ts = parse_tasks(
        "{\"version\":1,\"tasks\":["
        "{\"name\":\"hello\",\"level\":6,\"affinity\":[1,0]},"
        "{\"name\":\"bench_a\",\"affinity\":[0,1]},"
        "{\"name\":\"bad_aff\",\"level\":2,\"affinity\":[2,0]}"
        "]}",
        &tasks);
    ok("3 條 task", tasks.n_tasks == 3);
    ok("hello level=6", tasks.tasks[0].has_level && tasks.tasks[0].level == 6);
    ok("hello aff=(1,0)", tasks.tasks[0].aff[0] && !tasks.tasks[0].aff[1]);
    ok("bench_a 冇 level", !tasks.tasks[1].has_level);
    ok("bench_a aff=(0,1)", !tasks.tasks[1].aff[0] && tasks.tasks[1].aff[1]);
    ok("bad_aff 2 → 當 0 且 invalid", !tasks.tasks[2].aff[0] && ts.invalid > 0);
    // 2026-12-24：-2 = project tasks.json 的 build gate（唔編入 firmware）；
    // runtime 冇 build 這一步，只當佢係負數 → slot_will_run() 見 < 0 就唔啟動。
    // 若 parser 當 -2 超範圍「當冇寫」，就會 fallback 固件預設 level 4 → 反而會跑。
    ts = parse_tasks(
        "{\"version\":1,\"tasks\":["
        "{\"name\":\"build_gate\",\"level\":-2,\"affinity\":[1,0]},"
        "{\"name\":\"runtime_off\",\"level\":-1,\"affinity\":[1,0]}"
        "]}",
        &tasks);
    ok("-2 有 has_level 且 level=-2（唔 fallback 固件預設）",
       tasks.n_tasks == 2 && tasks.tasks[0].has_level && tasks.tasks[0].level == -2);
    ok("-2 同 -1 都唔算 invalid", ts.invalid == 0 &&
       tasks.tasks[1].has_level && tasks.tasks[1].level == -1);
    ts = parse_tasks(
        "{\"version\":1,\"tasks\":["
        "{\"name\":\"too_low\",\"level\":-3,\"affinity\":[1,0]}"
        "]}",
        &tasks);
    ok("-3 仍然超範圍 → 當冇寫", ts.invalid > 0 && !tasks.tasks[0].has_level);
    // 嚴格租戶 schema：affinity [1,1] 唔合法（整條當無效 → (0,0)）；
    // prio 只收 1..6（0／7–15 都 invalid，唔再為 SYSTEM 鏡像放寬）。
    ts = parse_tasks(
        "{\"version\":1,\"tasks\":["
        "{\"name\":\"bad\",\"affinity\":[1,1],\"prio\":8},"
        "{\"name\":\"ok\",\"affinity\":[1,0],\"prio\":6}"
        "]}",
        &tasks);
    ok("[1,1] affinity → 整條 (0,0)＋invalid；prio 8 → 唔收",
       tasks.n_tasks == 2 && ts.invalid == 2 &&
       !tasks.tasks[0].aff[0] && !tasks.tasks[0].aff[1] &&
       !tasks.tasks[0].has_prio &&
       tasks.tasks[1].aff[0] && !tasks.tasks[1].aff[1] &&
       tasks.tasks[1].has_prio && tasks.tasks[1].prio == 6);

    printf("[13b] tasks watchdog：optional tri-state\n");
    ts = parse_tasks(
        "{\"version\":1,\"tasks\":["
        "{\"name\":\"a\",\"affinity\":[1,0],\"watchdog\":true},"
        "{\"name\":\"b\",\"affinity\":[1,0],\"watchdog\":false},"
        "{\"name\":\"c\",\"affinity\":[1,0]},"
        "{\"name\":\"d\",\"affinity\":[1,0],\"watchdog\":1}"
        "]}", &tasks);
    ok("watchdog true", tasks.n_tasks == 4 && tasks.tasks[0].has_watchdog && tasks.tasks[0].watchdog);
    ok("watchdog false", tasks.tasks[1].has_watchdog && !tasks.tasks[1].watchdog);
    ok("watchdog 冇寫 → has=false（跟 loop 預設）", !tasks.tasks[2].has_watchdog);
    ok("watchdog 非 bool → invalid，has=false", ts.invalid > 0 && !tasks.tasks[3].has_watchdog);

    printf("[14] tasks 空 → 全部用固件宣告\n");
    ts = parse_tasks("{\"version\":1,\"tasks\":[]}", &tasks);
    ok("n_tasks=0", tasks.n_tasks == 0);

    // ── hardware：ETH（2026-11-08 起真的會被讀）──
    nc_hardware_cfg_t hw;
    nc_cfg_stat_t hs;

    printf("[15] hardware：缺檔 → eth.present=0（呼叫端改用內建腳位）\n");
    hs = parse_hw(NULL, &hw);
    ok("missing=1", hs.missing == 1);
    ok("present=0", !hw.eth.present);
    ok("enable=0", !hw.eth.enable);
    ok("mdc=-1", hw.eth.mdc == -1);
    ok("phy_type 預設 IP101", hw.eth.phy_type == NC_CFG_PHY_IP101);

    printf("[16] hardware：正常 ETH 段（mdio=52 在 P4 的 GPIO 範圍內）\n");
    hs = parse_hw("{\"version\":1,\"ETH\":{\"enable\":1,\"mdc\":31,\"mdio\":52,"
                  "\"ref_clk\":50,\"phy_addr\":1,\"phy_type\":\"IP101\","
                  "\"spi\":-1,\"cs\":-1,\"rst\":-1,\"int\":-1}}", &hw);
    ok("present=1", hw.eth.present);
    ok("enable=1", hw.eth.enable);
    ok("mdc=31", hw.eth.mdc == 31);
    ok("mdio=52（唔可以當超範圍）", hw.eth.mdio == 52);
    ok("ref_clk=50", hw.eth.ref_clk == 50);
    ok("phy_addr=1", hw.eth.phy_addr == 1);
    ok("phy_type=IP101", hw.eth.phy_type == NC_CFG_PHY_IP101);
    ok("spi/cs/rst/int 認得（unknown=0）", hs.unknown == 0);
    ok("零 invalid", hs.invalid == 0);

    printf("[17] hardware：enable=0 是「明確關閉」，與「缺段」唔同\n");
    hs = parse_hw("{\"version\":1,\"ETH\":{\"enable\":0}}", &hw);
    ok("present=1（有寫就算）", hw.eth.present);
    ok("enable=0", !hw.eth.enable);

    printf("[18] hardware：enable 型別錯／GPIO 超範圍／phy_type 型別錯 → 用預設 + invalid\n");
    hs = parse_hw("{\"version\":1,\"ETH\":{\"enable\":\"yes\",\"mdc\":99,\"phy_type\":123}}",
                  &hw);
    ok("present=1", hw.eth.present);
    ok("enable 回 false", !hw.eth.enable);
    ok("mdc 回 -1", hw.eth.mdc == -1);
    ok("phy_type 回 IP101", hw.eth.phy_type == NC_CFG_PHY_IP101);
    ok("invalid>=3（三項都係型別／範圍錯）", hs.invalid >= 3);

    printf("[19] hardware：未知鍵只計數，仍然解析\n");
    hs = parse_hw("{\"version\":1,\"ETH\":{\"enable\":1,\"mdc_gpio\":31}}", &hw);
    ok("unknown>0", hs.unknown > 0);
    ok("仍然 present + enable", hw.eth.present && hw.eth.enable);

    printf("[19b] hardware：RMT 型別化（2026-12-03）\n");
    hs = parse_hw("{\"version\":1,\"RMT\":{\"enable\":1,\"list\":["
                  "{\"gpio\":48,\"mode\":\"tx\",\"dma\":1},"
                  "{\"gpio\":14,\"mode\":\"rx\",\"dma\":0},"
                  "{\"gpio\":7,\"mode\":\"tx\"},"
                  "{\"gpio\":-1}]}}", &hw);
    ok("n_rmt=3（gpio=-1 未接線唔算一條）", hw.n_rmt == 3);
    ok("rmt0：gpio=48、tx、dma=1", hw.rmt[0].gpio == 48 &&
       hw.rmt[0].mode == NC_RMT_MODE_TX && hw.rmt[0].dma == 1 && hw.rmt[0].enable);
    ok("rmt1：gpio=14、rx、dma=0", hw.rmt[1].gpio == 14 &&
       hw.rmt[1].mode == NC_RMT_MODE_RX && hw.rmt[1].dma == 0);
    ok("rmt2：dma 冇寫 → -1（自動）", hw.rmt[2].gpio == 7 && hw.rmt[2].dma == -1);
    ok("零 invalid", hs.invalid == 0);
    hs = parse_hw("{\"version\":1,\"RMT\":{\"enable\":1,\"list\":["
                  "{\"gpio\":48,\"mode\":\"both\"}]}}", &hw);
    ok("壞 mode → 唔建立 + invalid", hw.n_rmt == 0 && hs.invalid > 0);
    hs = parse_hw("{\"version\":1,\"RMT\":{\"enable\":0,\"list\":[{\"gpio\":48}]}}", &hw);
    ok("enable=0 → n_rmt=0", hw.n_rmt == 0);

    printf("[19d] hardware：I2C typed（2026-12-22）\n");
    hs = parse_hw("{\"version\":1,\"I2C\":{\"enable\":1,\"list\":["
                  "{\"freq\":400000,\"GPIO\":{\"scl\":18,\"sda\":17}},"
                  "{\"GPIO\":{\"scl\":null,\"sda\":null}},"
                  "{\"freq\":10000,\"GPIO\":{\"scl\":21,\"sda\":22}}]}}", &hw);
    ok("n_i2c=2（null 那條跳過）", hw.n_i2c == 2);
    ok("i2c0：sda=17 scl=18 400k", hw.i2c[0].sda == 17 && hw.i2c[0].scl == 18 &&
       hw.i2c[0].freq_hz == 400000 && hw.i2c[0].enable);
    ok("i2c1：sda=22 scl=21 10k", hw.i2c[1].sda == 22 && hw.i2c[1].scl == 21 &&
       hw.i2c[1].freq_hz == 10000);
    ok("零 invalid", hs.invalid == 0);
    hs = parse_hw("{\"version\":1,\"I2C\":{\"enable\":1,\"list\":["
                  "{\"GPIO\":{\"scl\":5,\"sda\":5}}]}}", &hw);
    ok("sda==scl → 唔建立 + defaulted", hw.n_i2c == 0 && hs.defaulted > 0);
    hs = parse_hw("{\"version\":1,\"I2C\":{\"enable\":0,\"list\":["
                  "{\"GPIO\":{\"scl\":18,\"sda\":17}}]}}", &hw);
    ok("enable=0 → n_i2c=0", hw.n_i2c == 0);

    printf("[19c] hardware：PWM 精度／d_stay（2026-12-22；dStay 舊名相容）\n");
    hs = parse_hw("{\"version\":1,\"PWM\":{\"enable\":1,\"list\":["
                  "{\"GPIO\":21,\"freq\":5000,\"resolution\":10,\"duty\":512,\"d_stay\":300},"
                  "{\"GPIO\":22,\"duty\":4095,\"dStay\":2048},"
                  "{\"GPIO\":-1}]}}", &hw);
    ok("n_pwm=2（GPIO=-1 唔算一條）", hw.n_pwm == 2);
    ok("pwm0：freq=5000、resolution=10、duty=512、d_stay=300",
       hw.pwm[0].freq_hz == 5000 && hw.pwm[0].resolution_bits == 10 &&
       hw.pwm[0].duty == 512 && hw.pwm[0].d_stay == 300);
    ok("pwm1：舊 dStay=2048 仍然讀到、resolution 預設 12",
       hw.pwm[1].d_stay == 2048 && hw.pwm[1].resolution_bits == 12);
    ok("零 invalid", hs.invalid == 0);
    hs = parse_hw("{\"version\":1,\"PWM\":{\"enable\":1,\"list\":["
                  "{\"GPIO\":23,\"resolution\":8,\"d_stay\":300}]}}", &hw);
    ok("d_stay > max_duty(8-bit 255) → 0 + invalid",
       hw.n_pwm == 1 && hw.pwm[0].d_stay == 0 && hs.invalid > 0);

    printf("[22] system：nc4.pool 已移除（2026-11-14）→ 只計 unknown，不影響解析\n");
    {
        // 舊檔仍然讀得入：pool 當未知鍵（unknown++），links／routes 照常。
        nc_system_cfg_t ps;
        nc_cfg_stat_t st = parse_sys(
            "{\"version\":1,\"nc4\":{"
            "\"pool\":[{\"name\":\"small\",\"size\":512,\"count\":6}],"
            "\"links\":[{\"name\":\"UART\",\"kind\":\"uart\"}],"
            "\"routes\":[{\"in\":\"UART\",\"out\":[\"decode0\"]}]}}",
            &ps);
        ok("pool 只係未知鍵（unknown>0）", st.unknown > 0);
        ok("唔算 invalid（舊檔唔會壞）", st.invalid == 0);
        ok("links 照解析（1 條 UART）", ps.n_links == 1 &&
           strcmp(ps.links[0].name, "UART") == 0);
        ok("routes 照解析（1 列）", ps.n_routes == 1 &&
           strcmp(ps.routes[0].in, "UART") == 0);
    }

#ifndef PRESET_SYSTEM
#define PRESET_SYSTEM ""
#endif
    if (PRESET_SYSTEM[0] != '\0') {
        printf("[20] 真的出廠 system.json（%s）\n", PRESET_SYSTEM);
        FILE *f = fopen(PRESET_SYSTEM, "rb");
        ok("開得到預置", f != NULL);
        if (f != NULL) {
            static char buf[64 * 1024];
            const size_t n = fread(buf, 1, sizeof(buf) - 1, f);
            fclose(f);
            buf[n] = '\0';
            cJSON *root = cJSON_Parse(buf);
            ok("預置是合法 JSON", root != NULL);
            if (root != NULL) {
                nc_cfg_stat_t ps;
                (void)nc_cfg_apply_system(root, &sys, &ps);
                ok("預置解析零 invalid", ps.invalid == 0);
                ok("預置有 6 條 link", sys.n_links == 6);
                ok("預置有 7 列 route", sys.n_routes == 7);
                ok("預置 CDC 啟用", sys.links[0].enable);
                cJSON_Delete(root);
            }
        }
    }

    printf("[21] 真的出廠 hardware.json\n");
#ifdef PRESET_HARDWARE_P4
    check_preset_hw(PRESET_HARDWARE_P4, 1);   // P4 這塊板有 ETH
#endif
#ifdef PRESET_HARDWARE_S3
    check_preset_hw(PRESET_HARDWARE_S3, 0);   // S3 沒有 ETH
    check_preset_hw(PRESET_HARDWARE_PANEL, 0); // Control-Panel-F（PIN／SPI enable=1）
#endif

    printf("[22] ENC 旋鈕（hardware 型別化；PCNT phases／filter_ns）\n");
    {
        const char *hw_enc =
            "{\"version\":1,\"ENC\":{\"enable\":1,\"list\":[{\"GPIO\":"
            "{\"a\":41,\"b\":42,\"confirm\":2,\"back\":1},"
            "\"invert\":true,\"steps\":2,\"phases\":2,\"filter_ns\":800}]}}";
        nc_hardware_cfg_t hw;
        nc_cfg_stat_t st = parse_hw(hw_enc, &hw);
        ok("ENC 解析零 invalid", st.invalid == 0);
        ok("ENC 一條、a/b/confirm/back 正確",
           hw.n_enc == 1 && hw.enc[0].enable && hw.enc[0].a == 41 &&
           hw.enc[0].b == 42 && hw.enc[0].confirm == 2 && hw.enc[0].back == 1);
        ok("ENC invert／steps／phases／filter",
           hw.enc[0].invert && hw.enc[0].steps == 2 &&
           hw.enc[0].phases == 2 && hw.enc[0].filter_ns == 800);

        // 冇寫 phases／steps／filter_ns：預設 4／4／1000 ns（一格 4 個正交 edge＝一步）。
        const char *def_enc =
            "{\"version\":1,\"ENC\":{\"enable\":1,\"list\":[{\"GPIO\":"
            "{\"a\":41,\"b\":42}}]}}";
        nc_cfg_stat_t dst = parse_hw(def_enc, &hw);
        ok("ENC 預設 phases/steps/filter", dst.invalid == 0 && hw.enc[0].phases == 4 &&
           hw.enc[0].steps == 4 && hw.enc[0].filter_ns == 1000);

        // 只寫 phases=2、冇 steps：steps 跟 phases（2 個 count = 1 步），唔可以變 4。
        const char *ph2_enc =
            "{\"version\":1,\"ENC\":{\"enable\":1,\"list\":[{\"GPIO\":"
            "{\"a\":41,\"b\":42},\"phases\":2}]}}";
        nc_cfg_stat_t p2st = parse_hw(ph2_enc, &hw);
        ok("ENC phases=2 冇 steps → steps=2", p2st.invalid == 0 &&
           hw.enc[0].phases == 2 && hw.enc[0].steps == 2);

        // phases=3 冇意義 → invalid，但照用 4，唔會令整條 ENC 消失。
        const char *bad_ph =
            "{\"version\":1,\"ENC\":{\"enable\":1,\"list\":[{\"GPIO\":"
            "{\"a\":41,\"b\":42},\"phases\":3}]}}";
        nc_cfg_stat_t pst = parse_hw(bad_ph, &hw);
        ok("ENC phases=3 → invalid＋回 4", pst.invalid > 0 && hw.n_enc == 1 &&
           hw.enc[0].phases == 4);

        const char *bad_enc =
            "{\"version\":1,\"ENC\":{\"enable\":1,\"list\":[{\"GPIO\":"
            "{\"a\":41,\"b\":41}}]}}";
        nc_cfg_stat_t bst = parse_hw(bad_enc, &hw);
        ok("ENC a==b → 唔收", hw.n_enc == 0 && bst.invalid > 0);
    }

    printf("[23] TFT 面板（hardware wiring + devices driver.json）\n");
    {
        // A) wiring：SPI 用 data[]（1 條）＋ TFT 段（腳位只在 hardware）
        const char *hw_json =
            "{\"version\":1,"
            "\"SPI\":{\"enable\":1,\"list\":[{\"baudrate\":80000000,"
            "\"GPIO\":{\"sck\":21,\"miso\":-1,\"data\":[14]},\"host\":-1}]},"
            "\"TFT\":{\"enable\":1,\"bus\":{\"type\":\"spi\",\"index\":0},"
            "\"GPIO\":{\"cs\":11,\"dc\":12,\"rst\":13,\"bl\":10}}}";
        nc_hardware_cfg_t hw;
        nc_cfg_stat_t st = parse_hw(hw_json, &hw);
        ok("TFT wiring 解析零 invalid", st.invalid == 0);
        ok("SPI data[] 1 條（n_data=1、data[0]=14）",
           hw.n_spi == 1 && hw.spi[0].n_data == 1 && hw.spi[0].data[0] == 14);
        ok("TFT hardware enable/bus/cs/dc/rst/bl 正確",
           hw.tft.enable && hw.tft.bus_kind == NC_TFT_BUS_SPI && hw.tft.bus == 0 &&
           hw.tft.cs == 11 && hw.tft.dc == 12 &&
           hw.tft.rst == 13 && hw.tft.bl == 10);

        // B) bus index 指唔到 SPI list → TFT 唔 enabled（唔會靜默用錯 bus）
        const char *bad_bus =
            "{\"version\":1,\"SPI\":{\"enable\":1,\"list\":[{\"GPIO\":{\"sck\":21,\"data\":[14]}}]},"
            "\"TFT\":{\"enable\":1,\"bus\":{\"type\":\"spi\",\"index\":3},"
            "\"GPIO\":{\"cs\":11}}}";
        parse_hw(bad_bus, &hw);
        ok("TFT bus.index 越界 → enable=false", !hw.tft.enable);

        // C) QSPI：4 條 data → n_data=4
        const char *qspi =
            "{\"version\":1,\"SPI\":{\"enable\":1,\"list\":[{\"GPIO\":"
            "{\"sck\":21,\"data\":[14,15,16,17]}}]}}";
        parse_hw(qspi, &hw);
        ok("SPI data[4] → n_data=4（QSPI 自動）", hw.n_spi == 1 && hw.spi[0].n_data == 4);

        // C2) I80 TFT：bus.type=i80 → bus_kind=I80，index 指 I80.list
        const char *hw_i80 =
            "{\"version\":1,\"I80\":{\"enable\":1,\"list\":[{\"data\":[4,5,6,7,8,9,10,11],"
            "\"wr\":12,\"dc\":13,\"freq\":20000000}]},"
            "\"TFT\":{\"enable\":1,\"bus\":{\"type\":\"i80\",\"index\":0},"
            "\"GPIO\":{\"cs\":15,\"rst\":16,\"bl\":17}}}";
        parse_hw(hw_i80, &hw);
        ok("TFT i80：bus_kind=I80、bus=0、cs/rst/bl",
           hw.tft.enable && hw.tft.bus_kind == NC_TFT_BUS_I80 && hw.tft.bus == 0 &&
           hw.tft.cs == 15 && hw.tft.rst == 16 && hw.tft.bl == 17);
        ok("I80.list[0] 8-bit、wr/dc 有解析",
           hw.n_i80 == 1 && hw.i80[0].n_data == 8 && hw.i80[0].bus_width == 8 &&
           hw.i80[0].wr == 12 && hw.i80[0].dc == 13);

        const char *bad_i80 =
            "{\"version\":1,\"I80\":{\"enable\":1,\"list\":[{\"data\":[4,5,6,7,8,9,10,11],"
            "\"wr\":12,\"dc\":13}]},"
            "\"TFT\":{\"enable\":1,\"bus\":{\"type\":\"i80\",\"index\":1},"
            "\"GPIO\":{\"cs\":15}}}";
        parse_hw(bad_i80, &hw);
        ok("TFT i80 index 越界 → enable=false", !hw.tft.enable);

        // D) driver.json TFT：只放參數，冇腳位
        const char *dev_json =
            "{\"version\":1,\"TFT\":{\"enable\":1,\"bus\":{\"type\":\"spi\",\"index\":0},"
            "\"profile\":\"ST7789\",\"width\":240,\"height\":320,\"rotation\":90,"
            "\"color_order\":\"RGB\",\"invert\":0,\"init_variant\":0}}";
        nc_devices_cfg_t dv;
        nc_cfg_stat_t dst = parse_dev(dev_json, &dv);
        ok("devices TFT 解析零 invalid", dst.invalid == 0);
        ok("devices TFT present/enable", dv.tft.present && dv.tft.enable);
        ok("devices TFT profile/尺寸/rotation",
           strcmp(dv.tft.profile, "ST7789") == 0 && dv.tft.width == 240 &&
           dv.tft.height == 320 && dv.tft.rotation == 90);
        ok("devices TFT 冇腳位欄位（腳位在 hardware）",
           dv.tft.init_variant == 0 && dv.tft.color_order == 0 && dv.tft.invert == 0);

        // G) TFT.pipeline：stage 鏈／slots／tile_lines 由 driver.json 揀
        const char *dev_pipe =
            "{\"version\":1,\"TFT\":{\"enable\":1,\"profile\":\"ST7789\","
            "\"pipeline\":{\"slots\":2,\"tile_lines\":16,\"stages\":["
            "{\"stage\":\"fmt\"},"
            "{\"stage\":\"brightness\",\"percent\":80},"
            "{\"stage\":\"gamma\",\"gamma\":220,\"brightness\":90},"
            "{\"stage\":\"gain\",\"r\":110,\"g\":90,\"b\":100},"
            "{\"stage\":\"border\",\"color\":63488,\"width\":2},"
            "{\"stage\":\"invert\"}]}}}";
        nc_cfg_stat_t pst2 = parse_dev(dev_pipe, &dv);
        ok("TFT.pipeline 解析零 invalid", pst2.invalid == 0);
        ok("pipeline present／slots／tile_lines",
           dv.tft.pipeline.present && dv.tft.pipeline.slots == 2 &&
           dv.tft.pipeline.tile_lines == 16 && dv.tft.pipeline.errors == 0);
        ok("pipeline 6 個 stage", dv.tft.pipeline.n_stages == 6);
        ok("stage kinds 順序",
           dv.tft.pipeline.stages[0].kind == NC_DISP_STAGE_FMT &&
           dv.tft.pipeline.stages[1].kind == NC_DISP_STAGE_BRIGHTNESS &&
           dv.tft.pipeline.stages[2].kind == NC_DISP_STAGE_GAMMA &&
           dv.tft.pipeline.stages[3].kind == NC_DISP_STAGE_GAIN &&
           dv.tft.pipeline.stages[4].kind == NC_DISP_STAGE_BORDER &&
           dv.tft.pipeline.stages[5].kind == NC_DISP_STAGE_INVERT);
        ok("stage 參數",
           dv.tft.pipeline.stages[1].a == 80 &&
           dv.tft.pipeline.stages[2].a == 220 && dv.tft.pipeline.stages[2].b == 90 &&
           dv.tft.pipeline.stages[3].a == 110 && dv.tft.pipeline.stages[3].b == 90 &&
           dv.tft.pipeline.stages[3].c == 100 &&
           dv.tft.pipeline.stages[4].color == 63488 &&
           dv.tft.pipeline.stages[4].a == 2);
        ok("冇 pipeline 段 = present false（用預設鏈）",
           !dv.tft.pipeline.present || dv.tft.pipeline.n_stages == 6);

        // 未知 stage：要記 invalid＋errors，唔可以靜靜當冇事
        const char *dev_bad_pipe =
            "{\"version\":1,\"TFT\":{\"enable\":1,\"profile\":\"ST7789\","
            "\"pipeline\":{\"stages\":[{\"stage\":\"nope\"},{\"stage\":\"invert\"}]}}}";
        nc_cfg_stat_t bst = parse_dev(dev_bad_pipe, &dv);
        ok("未知 stage → invalid／errors>0",
           bst.invalid > 0 && dv.tft.pipeline.errors > 0 &&
           dv.tft.pipeline.n_stages == 1);

        // E) TFT 已從「未支援 device」名單移除 → 唔會 count unimpl
        ok("TFT 唔再係 unimpl device", dv.n_unimpl == 0);

        // F) BGR／invert 有跟
        const char *dev_bgr =
            "{\"version\":1,\"TFT\":{\"enable\":1,\"profile\":\"ST7789\","
            "\"color_order\":\"BGR\",\"invert\":1,\"rotation\":0}}";
        parse_dev(dev_bgr, &dv);
        ok("devices TFT BGR + invert 有解析", dv.tft.color_order == 1 && dv.tft.invert == 1);

        // G2) LED_PCA9685：逐塊獨立 address，block write（唔用 ALLCALL）。
        const char *dev_pca =
            "{\"version\":1,\"LED_PCA9685\":{\"enable\":1,\"list\":["
            "{\"bus\":{\"type\":\"i2c\",\"index\":0},"
            "\"address\":[\"0x40\",\"0x41\"],\"px\":16,\"d_stay\":2048},"
            "{\"bus\":{\"type\":\"i2c\",\"index\":0},"
            "\"address\":[66],\"px\":8,\"d_stay\":0}]}}";
        nc_cfg_stat_t pcst = parse_dev(dev_pca, &dv);
        ok("LED_PCA9685 解析零 invalid", pcst.invalid == 0);
        ok("LED_PCA9685 backend/led_decl", dv.led_decl &&
           dv.led.backend == NC_LED_BACKEND_PCA9685 && dv.led.enable);
        ok("LED_PCA9685 3 blocks flatten", dv.led.pca_n == 3 &&
           dv.led.pca_addr[0] == 0x40 && dv.led.pca_addr[1] == 0x41 &&
           dv.led.pca_addr[2] == 0x42);
        ok("LED_PCA9685 px total=40、channels、d_stay",
           dv.led.px == 40 && dv.led.pca_px[0] == 16 && dv.led.pca_px[2] == 8 &&
           dv.led.pca_dstay[0] == 2048 && dv.led.pca_dstay[2] == 0);
        const char *dev_pca_bad =
            "{\"version\":1,\"LED_PCA9685\":{\"enable\":1,\"list\":["
            "{\"bus\":{\"type\":\"i2c\",\"index\":0},"
            "\"address\":[\"0x70\"],\"px\":16}]}}";
        nc_cfg_stat_t pbst = parse_dev(dev_pca_bad, &dv);
        ok("ALLCALL 0x70 → invalid、唔啟用", pbst.invalid > 0 && !dv.led.enable);
    }

    printf("[24] 晶片能力 → 出廠預設（CDC 先、貼身、單核）\n");
    ok("S3 在表裡", nc_cfg_chip_find("esp32s3") != NULL);
    ok("P4 在表裡", nc_cfg_chip_find("esp32p4") != NULL);
    ok("新晶片查唔到 → NULL", nc_cfg_chip_find("esp32x9") == NULL);
    ok("NULL id → NULL", nc_cfg_chip_find(NULL) == NULL);

    // S3：出廠用 USJ（usb_jtag0）＋ uart0；雙核 → uart0 去 decode1；出廠唔交 FAT。
    nc_cfg_defaults_set_chip(nc_cfg_chip_find("esp32s3"));
    (void)parse_sys(NULL, &sys);
    const nc_link_cfg_t *usb = link(&sys, "usb_jtag0");
    ok("S3 預設 USB = usb_jtag0（USJ 先，可改 config 換 cdc0）",
       usb != NULL && usb->kind == NC_LINK_USBJTAG && usb->enable);
    ok("S3 usb_jtag0 region 4,128（貼身，4 KB chunk 幀 4,115）",
       usb != NULL && usb->rx.region == NC_CFG_USB_RX_REGION);
    ok("S3 預設冇 cdc0 link（要 OTG 才自己加）", link(&sys, "cdc0") == NULL);
    ok("S3 usb.msc=0 / cdc_log=1", sys.usb_msc == 0 && sys.usb_cdc_log == 1);
    const nc_route_cfg_t *r = route(&sys, "usb_jtag0");
    ok("S3 usb_jtag0 路由去 decode0", r != NULL && r->n_out == 1 &&
                                      strcmp(r->out[0], "decode0") == 0);
    r = route(&sys, "uart0");
    ok("S3 uart0 路由去 decode1", r != NULL && r->n_out == 1 &&
                                  strcmp(r->out[0], "decode1") == 0);

    // C3：只有 USJ → usb_jtag0；單核 → 所有路由去 decode0。
    nc_cfg_defaults_set_chip(nc_cfg_chip_find("esp32c3"));
    (void)parse_sys(NULL, &sys);
    usb = link(&sys, "usb_jtag0");
    ok("C3 預設 USB = usb_jtag0", usb != NULL && usb->kind == NC_LINK_USBJTAG && usb->enable);
    ok("C3 usb_jtag0 region 4,128", usb != NULL && usb->rx.region == NC_CFG_USB_RX_REGION);
    ok("C3 冇 cdc0 link", link(&sys, "cdc0") == NULL);
    r = route(&sys, "uart0");
    ok("C3 單核：uart0 路由去 decode0", r != NULL && r->n_out == 1 &&
                                        strcmp(r->out[0], "decode0") == 0);
    ok("C3 冇任何 decode1 路由", route(&sys, "decode1") == NULL);

    // P4：出廠也是 USJ（usb_jtag0）；OTG 由用戶改 config。
    nc_cfg_defaults_set_chip(nc_cfg_chip_find("esp32p4"));
    (void)parse_sys(NULL, &sys);
    usb = link(&sys, "usb_jtag0");
    ok("P4 預設 USB = usb_jtag0", usb != NULL && usb->kind == NC_LINK_USBJTAG);
    r = route(&sys, "uart0");
    ok("P4 uart0 路由去 decode1", r != NULL && r->n_out == 1 &&
                                  strcmp(r->out[0], "decode1") == 0);

    // 冇 USB 的晶片：只剩 uart0，兩個 USB 開關都關。
    nc_cfg_defaults_set_chip(nc_cfg_chip_find("esp32"));
    (void)parse_sys(NULL, &sys);
    ok("ESP32 只有 1 條 link（uart0）", sys.n_links == 1 &&
                                       strcmp(sys.links[0].name, "uart0") == 0);
    ok("ESP32 usb.cdc_log=0", sys.usb_cdc_log == 0);

    // 未知晶片：保守當 S3（CDC + 2 核），唔會砌出一條起唔到的線。
    nc_cfg_defaults_set_chip(NULL);
    (void)parse_sys(NULL, &sys);
    ok("未知晶片 → 保守 cdc0 + 2 核", link(&sys, "cdc0") != NULL &&
                                      (route(&sys, "uart0") != NULL &&
                                       strcmp(route(&sys, "uart0")->out[0], "decode1") == 0));

    // kind 的字串名要同 config 檔寫的一模一樣（log／STATUS 靠它指路）。
    ok("kind name cdc", strcmp(nc_cfg_kind_name(NC_LINK_CDC), "cdc") == 0);
    ok("kind name usb_jtag", strcmp(nc_cfg_kind_name(NC_LINK_USBJTAG), "usb_jtag") == 0);

    // 用戶明確寫 links[] 就唔受晶片預設影響（預設只在缺項時出現）。
    nc_cfg_defaults_set_chip(nc_cfg_chip_find("esp32c3"));
    (void)parse_sys("{\"version\":1,\"nc4\":{\"links\":["
                    "{\"name\":\"uart0\",\"kind\":\"uart\"}]}}", &sys);
    ok("用戶只寫 uart0 → 冇 usb_jtag0", link(&sys, "usb_jtag0") == NULL);

    printf("[23b] kind:\"usb\"：personality 由 hardware USB.list 決定"
           "（host stub：USB.list[0]=usj-fs）\n");
    {
        nc_system_cfg_t us;
        nc_cfg_stat_t ust;
        // index 就是 USB.list index；name 可省略 → 自動生成 usb0
        ust = parse_sys("{\"version\":1,\"nc4\":{\"links\":["
                        "{\"kind\":\"usb\",\"index\":0,\"msc\":1}]}}", &us);
        const nc_link_cfg_t *ul = link(&us, "usb0");
        ok("冇寫 name → 生成 usb0", ul != NULL);
        ok("kind:usb + index:0 → USJ（由 USB.list[0].phy 決定）",
           ul != NULL && ul->kind == NC_LINK_USBJTAG);
        ok("usb_port 記住 index=0", ul != NULL && ul->usb_port == 0);
        ok("per-link msc=1", ul != NULL && ul->msc == 1);
        ok("解析零 invalid", ust.invalid == 0);

        // hardware 冇這條 port（stub 只認 port 0）→ 這條 link 不建立，而且要計 invalid。
        ust = parse_sys("{\"version\":1,\"nc4\":{\"links\":["
                        "{\"kind\":\"usb\",\"index\":1}]}}", &us);
        ok("USB.list 冇 index 1 → 不建立 + invalid", us.n_links == 0 && ust.invalid > 0);

        // 舊檔兼容：直接寫 kind:\"usb_jtag\" 仍然接受。
        ust = parse_sys("{\"version\":1,\"nc4\":{\"links\":["
                        "{\"name\":\"usb_jtag0\",\"kind\":\"usb_jtag\",\"index\":0}]}}", &us);
        ul = link(&us, "usb_jtag0");
        ok("舊式 kind:usb_jtag 仍然接受", ul != NULL && ul->kind == NC_LINK_USBJTAG);

        // msc 是 per-link、預設 0（唔交碟）；global usb.msc 已停用，唔會 fallback。
        ust = parse_sys("{\"version\":1,\"nc4\":{\"links\":["
                        "{\"kind\":\"uart\",\"index\":0}]}}", &us);
        ul = link(&us, "uart0");
        ok("link 冇寫 msc → 0（per-link 預設，唔再 fallback global）", ul != NULL && ul->msc == 0);
    }

    printf("[24] 核數收斂（B03 capability）：單核把「兩核」的 config 併成一核\n");
    {
        nc_system_cfg_t ms;
        nc_tasks_cfg_t mt;
        (void)parse_sys("{\"version\":1,\"nc4\":{\"routes\":["
                        "{\"in\":\"UART\",\"out\":[\"decode1\",\"TCP\"]},"
                        "{\"in\":\"CDC\",\"out\":[\"decode0\"]},"
                        "{\"in\":\"nctx\",\"out\":[\"decode10\"]}]}}", &ms);
        (void)parse_tasks("{\"version\":1,\"tasks\":["
                          "{\"name\":\"a\",\"affinity\":[0,1]},"
                          "{\"name\":\"b\",\"affinity\":[1,0]},"
                          "{\"name\":\"c\",\"affinity\":[1,1]},"
                          "{\"name\":\"d\"}]}", &mt);

        // 雙核：一個 byte 都唔改（用戶寫咩就係咩）。
        const nc_cfg_merge_t m2 = nc_cfg_merge_cores_in(&ms, &mt, 2);
        ok("雙核：routes/tasks 都 0", m2.routes == 0 && m2.tasks == 0);
        ok("雙核：UART 仍然 decode1", strcmp(ms.routes[0].out[0], "decode1") == 0);
        ok("雙核：a 仍然 (0,1)", !mt.tasks[0].aff[0] && mt.tasks[0].aff[1]);

        // 單核：routes 的 decode1 → decode0，任務的 core1 → core0。
        const nc_cfg_merge_t m1 = nc_cfg_merge_cores_in(&ms, &mt, 1);
        ok("單核：1 條 route 的 decode1 被收斂", m1.routes == 1);
        ok("單核：UART → decode0", strcmp(ms.routes[0].out[0], "decode0") == 0);
        ok("單核：同一列的轉寄目的地（TCP）不動",
           strcmp(ms.routes[0].out[1], "TCP") == 0);
        ok("單核：decode10 唔會當成 decode1",
           strcmp(ms.routes[2].out[0], "decode10") == 0);
        ok("雙核：c 非法 (1,1) 已被 parser 清零", !mt.tasks[2].aff[0] && !mt.tasks[2].aff[1]);
        ok("單核：1 條任務搬核（a；b 本來就喺 core0，c 非法已清零）", m1.tasks == 1);
        ok("單核：a (0,1) → (1,0)", mt.tasks[0].aff[0] && !mt.tasks[0].aff[1]);
        ok("單核：b (1,0) 不動", mt.tasks[1].aff[0] && !mt.tasks[1].aff[1]);
        ok("單核：c 非法 (1,1) 仍 (0,0)", !mt.tasks[2].aff[0] && !mt.tasks[2].aff[1]);
        ok("單核：d 未寫 (0,0) 仍然唔跑（合併 ≠ 幫你開任務）",
           !mt.tasks[3].aff[0] && !mt.tasks[3].aff[1]);
        const nc_cfg_merge_t again = nc_cfg_merge_cores_in(&ms, &mt, 1);
        ok("單核：再跑一次 = 0（冪等）", again.routes == 0 && again.tasks == 0);
    }

    printf("[25] resources：外部任務資源表（2026-11-17 新增的層）\n");
    {
        nc_resources_cfg_t res;

        // 缺檔：missing，但表要是「空表」而不是壞掉
        nc_cfg_stat_t rs = parse_res(NULL, &res);
        ok("缺檔 → missing=1", rs.missing == 1);
        ok("缺檔 → 空表", res.n_res == 0);

        rs = parse_res(
            "{\"version\":1,\"resources\":["
            "{\"name\":\"led.frame\",\"type\":\"buf\",\"provider\":\"pixel\",\"bytes\":2704},"
            "{\"name\":\"i2c0\",\"type\":\"hw\",\"provider\":\"hw\",\"exclusive\":true},"
            "{\"name\":\"echo\",\"type\":\"cmd\",\"provider\":\"nc4\"},"
            "{\"name\":\"caps\",\"type\":\"provide\",\"provider\":\"sys\"},"
            "{\"name\":\"mod\",\"type\":\"module\"}"
            "]}", &res);
        ok("5 條資源", res.n_res == 5);
        ok("buf: name/type/provider/bytes",
           strcmp(res.res[0].name, "led.frame") == 0 && res.res[0].type == 0 &&
           strcmp(res.res[0].provider, "pixel") == 0 && res.res[0].bytes == 2704);
        ok("hw: exclusive=1", res.res[1].type == 2 && res.res[1].exclusive);
        ok("cmd 型別", res.res[2].type == 1 && strcmp(res.res[2].provider, "nc4") == 0);
        ok("provide 型別", res.res[3].type == 3);
        ok("module 型別", res.res[4].type == 4);
        ok("正常檔零 invalid", rs.invalid == 0);

        // type 不認識 → 整條跳過（不是靜靜收一條 type=0）
        rs = parse_res("{\"version\":1,\"resources\":["
                       "{\"name\":\"a\",\"type\":\"lol\"},"
                       "{\"name\":\"b\",\"type\":\"buf\"}]}", &res);
        ok("未知 type → 跳過該條", res.n_res == 1 && strcmp(res.res[0].name, "b") == 0);
        ok("未知 type → invalid>0", rs.invalid > 0);

        // name 太長（>= 24）→ 跳過；唔可以截斷成另一個名
        rs = parse_res("{\"version\":1,\"resources\":["
                       "{\"name\":\"A-VERY-LONG-RESOURCE-NAME-X\",\"type\":\"buf\"},"
                       "{\"name\":\"ok\",\"type\":\"buf\"}]}", &res);
        ok("名太長 → 跳過", res.n_res == 1 && strcmp(res.res[0].name, "ok") == 0);
        ok("名太長 → invalid>0", rs.invalid > 0);

        // provider 冇寫 → 收進來但計 defaulted
        rs = parse_res("{\"version\":1,\"resources\":[{\"name\":\"a\",\"type\":\"buf\"}]}", &res);
        ok("冇 provider → 仍然收", res.n_res == 1 && res.res[0].provider[0] == '\0');
        ok("冇 provider → defaulted>0", rs.defaulted > 0);

        // bytes 負數 → 保留條目（0）並計 invalid
        rs = parse_res("{\"version\":1,\"resources\":["
                       "{\"name\":\"a\",\"type\":\"buf\",\"bytes\":-1}]}", &res);
        ok("負 bytes → 0", res.n_res == 1 && res.res[0].bytes == 0);
        ok("負 bytes → invalid>0", rs.invalid > 0);

        // version 不符 → 整層回預設（空表），但仍然成功
        rs = parse_res("{\"version\":2,\"resources\":[{\"name\":\"a\",\"type\":\"buf\"}]}", &res);
        ok("version 2 → bad_version=1", rs.bad_version == 1);
        ok("version 2 → 空表", res.n_res == 0);

        // resources 不是 array → invalid，空表
        rs = parse_res("{\"version\":1,\"resources\":{}}", &res);
        ok("resources 非陣列 → invalid>0", rs.invalid > 0);
        ok("resources 非陣列 → 空表", res.n_res == 0);

        // 空陣列 = 用戶明示冇外部資源（不是缺檔）
        rs = parse_res("{\"version\":1,\"resources\":[]}", &res);
        ok("空陣列 → n=0 且不是 missing", res.n_res == 0 && rs.missing == 0);

        // 超過上限：收 16 條，其餘計 invalid
        rs = parse_res("{\"version\":1,\"resources\":["
            "{\"name\":\"r0\",\"type\":\"buf\"},{\"name\":\"r1\",\"type\":\"buf\"},"
            "{\"name\":\"r2\",\"type\":\"buf\"},{\"name\":\"r3\",\"type\":\"buf\"},"
            "{\"name\":\"r4\",\"type\":\"buf\"},{\"name\":\"r5\",\"type\":\"buf\"},"
            "{\"name\":\"r6\",\"type\":\"buf\"},{\"name\":\"r7\",\"type\":\"buf\"},"
            "{\"name\":\"r8\",\"type\":\"buf\"},{\"name\":\"r9\",\"type\":\"buf\"},"
            "{\"name\":\"r10\",\"type\":\"buf\"},{\"name\":\"r11\",\"type\":\"buf\"},"
            "{\"name\":\"r12\",\"type\":\"buf\"},{\"name\":\"r13\",\"type\":\"buf\"},"
            "{\"name\":\"r14\",\"type\":\"buf\"},{\"name\":\"r15\",\"type\":\"buf\"},"
            "{\"name\":\"r16\",\"type\":\"buf\"}]}", &res);
        ok("只收 16 條", res.n_res == 16);
        ok("超過上限 → invalid>0", rs.invalid > 0);

        // 未知鍵只計數
        rs = parse_res("{\"version\":1,\"weird_top\":1,"
                       "\"resources\":[{\"name\":\"a\",\"type\":\"buf\",\"weird\":2}]}", &res);
        ok("未知鍵 → unknown>0", rs.unknown > 0);

        // 真的出廠檔（project preset）
        check_preset_res(PRESET_RESOURCES);
    }

    printf("\n%d/%d 項通過\n", checks - fails, checks);
    return fails == 0 ? 0 : 1;
}
