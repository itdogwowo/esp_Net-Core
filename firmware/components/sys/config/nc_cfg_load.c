// JSON → struct 的解析層。
//
// 這裡是「格式」的唯一入口：欄位的名字、型別、範圍、預設都在這幾個函式裡。
// 呼叫端（main / nc_task）只讀 struct，不再自己 cJSON_GetObjectItem。
//
// 解析規則（固定，不逐個欄位自訂）：
//   缺欄位          → 預設          （defaulted++）
//   型別錯／超範圍   → 預設          （invalid++）
//   不認識的鍵      → 忽略          （unknown++，向前兼容）
//   version 不符    → 整層用預設     （bad_version=1）
//   整份壞 JSON     → 整層用預設     （bad_json=1）
//   檔案不存在      → 整層用預設     （missing=1）
// 以上全部**不會寫回用戶的檔**。
#include "nc_cache_tbl.h"
#include "nc_cache_dict.h"
#include "nc_cfg.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>

#if defined(ESP_PLATFORM)
#include <sys/stat.h>
#include <unistd.h>
#include "esp_timer.h"
#endif

// host test（cfgstruct_test）直接編這個檔，冇 sdkconfig.h：要有 guard。
#if __has_include("sdkconfig.h")
#include "sdkconfig.h"
#endif
#include "esp_log.h"

static const char *TAG = "cfg";

static nc_system_cfg_t s_sys;
static nc_tasks_cfg_t  s_tasks;
static nc_resources_cfg_t s_resources;
static nc_cfg_stat_t   s_sys_stat;
static nc_cfg_stat_t   s_tasks_stat;
static nc_cfg_stat_t   s_resources_stat;
static nc_hardware_cfg_t s_hw;
static nc_cfg_stat_t   s_hw_stat;
static nc_devices_cfg_t s_dev;
static void cfg_ops_ensure(void);
static nc_cfg_stat_t   s_dev_stat;
static bool s_loaded;

// ── Task F：cfg 開機 cache 統計（status cfg.cache／log）──
static uint32_t s_cfg_cache_hit;
static uint32_t s_cfg_cache_raw_us;
static uint32_t s_cfg_cache_parse_us;
static uint32_t s_cfg_cache_blob_us;
static uint32_t s_cfg_cache_load_us;
static uint32_t s_cfg_cache_write_us;
static uint32_t s_cfg_cache_wstep[8];
static uint8_t  s_cfg_cache_pending;
#if defined(ESP_PLATFORM)
static uint32_t s_cfg_cache_save_key_all;
static uint32_t s_cfg_cache_save_key_hw;
static uint32_t s_cfg_cache_save_nfiles;
static esp_err_t cfg_boot_cached(void);
#endif

// ───────────────────────── 小工具 ─────────────────────────

static const cJSON *item(const cJSON *o, const char *key)
{
    return (o != NULL && cJSON_IsObject(o)) ? cJSON_GetObjectItemCaseSensitive(o, key) : NULL;
}

static int32_t get_int(const cJSON *o, const char *key, int32_t def,
                       int32_t lo, int32_t hi, nc_cfg_stat_t *st)
{
    const cJSON *v = item(o, key);
    if (v == NULL) {
        st->defaulted++;
        return def;
    }
    if (!cJSON_IsNumber(v)) {
        st->invalid++;
        return def;
    }
    const double d = v->valuedouble;
    if (!(d >= (double)lo && d <= (double)hi)) {
        st->invalid++;
        return def;
    }
    return (int32_t)d;
}

// 選填腳位：null／缺欄位都當「未設定」，不計 invalid（hardware.json 用 null 表示沒接）。
static int8_t get_pin_opt(const cJSON *o, const char *key, nc_cfg_stat_t *st)
{
    const cJSON *v = item(o, key);
    if (v == NULL || cJSON_IsNull(v)) {
        st->defaulted++;
        return -1;
    }
    if (!cJSON_IsNumber(v)) {
        st->invalid++;
        return -1;
    }
    const int x = v->valueint;
    if (x < -1 || x > NC_CFG_GPIO_MAX) {
        st->invalid++;
        return -1;
    }
    return (int8_t)x;
}

static bool get_bool(const cJSON *o, const char *key, bool def, nc_cfg_stat_t *st)
{
    const cJSON *v = item(o, key);
    if (v == NULL) {
        st->defaulted++;
        return def;
    }
    if (cJSON_IsBool(v)) {
        return cJSON_IsTrue(v);
    }
    if (cJSON_IsNumber(v) && (v->valueint == 0 || v->valueint == 1)) {
        return v->valueint != 0;
    }
    st->invalid++;
    return def;
}

static void get_str(const cJSON *o, const char *key, char *out, size_t cap,
                    const char *def, nc_cfg_stat_t *st)
{
    const cJSON *v = item(o, key);
    const char *d = (def != NULL) ? def : "";
    if (v == NULL) {
        st->defaulted++;        // 冇寫
        snprintf(out, cap, "%s", d);
        return;
    }
    // 寫了但不是字串 = 型別錯（要計 invalid，唔係 defaulted）——
    // 這兩種在 STATUS 上要分得出來，否則「打錯字」會看起來像「冇填」。
    if (!cJSON_IsString(v) || v->valuestring == NULL) {
        st->invalid++;
        snprintf(out, cap, "%s", d);
        return;
    }
    if (strlen(v->valuestring) >= cap) {
        st->invalid++;          // 放唔落就唔截斷：截斷會變成另一個名
        snprintf(out, cap, "%s", d);
        return;
    }
    snprintf(out, cap, "%s", v->valuestring);
}

static void note_unknown(const cJSON *o, const char *const *known, size_t n,
                         nc_cfg_stat_t *st)
{
    if (!cJSON_IsObject(o)) {
        return;
    }
    const cJSON *it = NULL;
    cJSON_ArrayForEach(it, o) {
        if (it->string == NULL) {
            continue;
        }
        bool ok = false;
        for (size_t i = 0; i < n; i++) {
            if (strcmp(it->string, known[i]) == 0) {
                ok = true;
                break;
            }
        }
        if (!ok) {
            st->unknown++;
        }
    }
}

static bool kind_parse(const char *s, nc_link_kind_t *out)
{
    static const char *const names[NC_LINK_KIND_MAX] = {
        [NC_LINK_CDC] = "cdc", [NC_LINK_UART] = "uart", [NC_LINK_TCP] = "tcp",
        [NC_LINK_WS] = "ws",   [NC_LINK_UDP] = "udp",
        [NC_LINK_HTTP] = "http",
        [NC_LINK_USBJTAG] = "usb_jtag",
        [NC_LINK_ESPNOW] = "espnow",
    };
    if (s == NULL || out == NULL) {
        return false;
    }
    for (int i = 0; i < NC_LINK_KIND_MAX; i++) {
        if (names[i] != NULL && strcasecmp(s, names[i]) == 0) {
            *out = (nc_link_kind_t)i;
            return true;
        }
    }
    return false;
}

// 字典 → 數值。JSON 保持人類可讀；struct 只存 enum（每個 link 省 22 B）。
static bool iface_parse(const char *s, uint8_t *out)
{
    if (s == NULL || out == NULL) {
        return false;
    }
    if (strcasecmp(s, "any") == 0)  { *out = NC_CFG_IFACE_ANY;  return true; }
    if (strcasecmp(s, "eth") == 0)  { *out = NC_CFG_IFACE_ETH;  return true; }
    if (strcasecmp(s, "wifi") == 0) { *out = NC_CFG_IFACE_WIFI; return true; }
    return false;
}

static bool service_parse(const char *s, uint8_t *out)
{
    if (s == NULL || out == NULL) {
        return false;
    }
    if (strcasecmp(s, "nc4") == 0)  { *out = NC_CFG_SVC_NC4; return true; }
    if (strcasecmp(s, "web") == 0)  { *out = NC_CFG_SVC_WEB; return true; }
    if (strcasecmp(s, "auto") == 0) { *out = NC_CFG_SVC_AUTO; return true; }
    return false;
}

static bool mem_parse(const char *s, uint8_t *out)
{
    if (s == NULL || out == NULL) {
        return false;
    }
    if (strcasecmp(s, "auto") == 0)  { *out = NC_CFG_MEM_AUTO;  return true; }
    if (strcasecmp(s, "sram") == 0)  { *out = NC_CFG_MEM_SRAM;  return true; }
    if (strcasecmp(s, "psram") == 0) { *out = NC_CFG_MEM_PSRAM; return true; }
    return false;
}

static bool phy_parse(const char *s, uint8_t *out)
{
    if (s == NULL || out == NULL) {
        return false;
    }
    if (strcasecmp(s, "IP101") == 0)   { *out = NC_CFG_PHY_IP101;   return true; }
    if (strcasecmp(s, "LAN8720") == 0) { *out = NC_CFG_PHY_LAN8720; return true; }
    if (strcasecmp(s, "DP83848") == 0) { *out = NC_CFG_PHY_DP83848; return true; }
    if (strcasecmp(s, "RTL8201") == 0) { *out = NC_CFG_PHY_RTL8201; return true; }
    if (strcasecmp(s, "generic") == 0) { *out = NC_CFG_PHY_GENERIC; return true; }
    return false;
}


// 複合 kind：eth_tcp / wifi_tcp / eth_udp / wifi_udp / eth_ws / wifi_ws
// 回傳 base kind，並把 iface 寫入 out_iface；composite=false 表示舊式 kind。
static bool kind_parse_transport(const char *s, nc_link_kind_t *out,
                                 char *out_iface, size_t iface_cap, bool *composite)
{
    if (s == NULL || out == NULL) return false;
    const char *base = s;
    const char *iface = "any";
    bool comp = false;
    if (strncmp(s, "eth_", 4) == 0) {
        base = s + 4; iface = "eth"; comp = true;
    } else if (strncmp(s, "wifi_", 5) == 0) {
        base = s + 5; iface = "wifi"; comp = true;
    }
    if (!kind_parse(base, out)) return false;
    if (comp) {
        if (iface_cap == 0) return false;
        snprintf(out_iface, iface_cap, "%s", iface);
    }
    if (composite) *composite = comp;
    return true;
}

// 讀一個 rx 數值欄位：只有「config 寫了而且合法」才回 true（給 rx_mask 用）。
static bool rx_take(const cJSON *rx, const char *key, int32_t lo, int32_t hi,
                    uint16_t *dst, nc_cfg_stat_t *st)
{
    const cJSON *v = item(rx, key);
    if (v == NULL) {
        st->defaulted++;
        return false;
    }
    if (!cJSON_IsNumber(v)) {
        st->invalid++;
        return false;
    }
    const double d = v->valuedouble;
    if (!(d >= (double)lo && d <= (double)hi)) {
        st->invalid++;
        return false;
    }
    *dst = (uint16_t)d;
    return true;
}

// ───────────────────────── system ─────────────────────────

static void parse_links(const cJSON *root, nc_system_cfg_t *out, nc_cfg_stat_t *st)
{
    const cJSON *arr = item(item(root, "nc4"), "links");
    if (arr == NULL) {
        st->defaulted++;        // 整段缺失 → 保留預設的通道（USB ＋ UART；USB 名／kind 看晶片）
        return;
    }
    if (!cJSON_IsArray(arr)) {
        st->invalid++;
        return;
    }

    out->n_links = 0;           // 有寫 links[] 就以它為準（空陣列 = 全部關閉）
    const cJSON *it = NULL;
    cJSON_ArrayForEach(it, arr) {
        if (out->n_links >= NC_CFG_MAX_LINKS) {
            st->invalid++;      // 超出上限：多出來的不建立（fail-visible）
            break;
        }
        nc_link_cfg_t l;
        memset(&l, 0, sizeof(l));
        l.usb_port = NC_CFG_USB_PORT_NONE;
        // msc：per-link，預設 0（唔交碟）。global usb.msc 已經唔再 fallback
        // （2026-11-17 定案），所以兩條路徑（呢度同 nc_cfg_defaults 的 add_link）
        // 一定要同一個值，否則「有冇 system.json」會得出唔同的 MSC 行為。
        l.msc = 0;

        const cJSON *nm = item(it, "name");
        const cJSON *kd = item(it, "kind");
        const char *kind_s = (kd != NULL && cJSON_IsString(kd) && kd->valuestring != NULL)
                             ? kd->valuestring : NULL;
        char iface_from_kind[8] = "any";
        bool composite = false;
        bool usb_family = false;
        if (kind_s != NULL && strcasecmp(kind_s, "usb") == 0) {
            // kind:"usb" = 硬件類別（同 uart／spi 一樣），不是 personality。
            // 真正的 kind（cdc／usb_jtag）要等 index／usb 欄位解析完，再去查
            // hardware 的 USB.list（見下面 usb_family 那一段）。
            usb_family = true;
        } else if (kind_s != NULL) {
            if (!kind_parse_transport(kind_s, &l.kind, iface_from_kind,
                                      sizeof(iface_from_kind), &composite)) {
                st->invalid++;
                continue;
            }
        } else if (cJSON_IsString(nm) && nm->valuestring != NULL) {
            // 舊式：冇 kind，由 name 推（CDC / UART）
            nc_link_kind_t k;
            if (!kind_parse(nm->valuestring, &k)) {
                st->invalid++;
                continue;
            }
            l.kind = k;
            st->defaulted++;
        } else {
            st->invalid++;      // 冇 name 又冇 kind
            continue;
        }

        const cJSON *idx = item(it, "index");
        l.index = 0;
        if (idx != NULL) {
            if (!cJSON_IsNumber(idx) || idx->valuedouble < 0 || idx->valuedouble > 255) {
                st->invalid++;
                continue;
            }
            l.index = (uint8_t)idx->valueint;
        } else {
            st->defaulted++;
        }

        l.enable = get_bool(it, "enable", true, st);
        // 半雙工回音抑制（預設關）：只對真的一線半雙工線有意思。
        l.echo = get_bool(it, "echo", false, st);

        // usb = hardware.json USB.list 的 index；讓 link 由「虛無的 kind」
        // 变成「指向具體 USB port」。未寫 = NONE。
        const cJSON *usb = item(it, "usb");
        if (usb != NULL) {
            if (!cJSON_IsNumber(usb) || usb->valuedouble < 0 || usb->valuedouble > 15) {
                st->invalid++;
                continue;
            }
            l.usb_port = (uint8_t)usb->valueint;
        }

        // msc：per-link；未寫 = 0（唔交碟，同 global usb.msc 脫鈎）
        const cJSON *msc = item(it, "msc");
        if (msc != NULL) {
            if (!cJSON_IsBool(msc) && !cJSON_IsNumber(msc)) {
                st->invalid++;
                continue;
            }
            l.msc = cJSON_IsBool(msc) ? (cJSON_IsTrue(msc) ? 1 : 0)
                                      : (msc->valueint ? 1 : 0);
        }

        // kind:"usb" → 真正的 personality。資料源是 hardware 的 USB.list：
        // wiring.json 的 USB.list[].phy 在 build 時生成 nc_port_usb_kind()，
        // 這裡經 nc_cfg_usb_default_kind() 查（0xFF = 這塊板冇這條 port）。
        // **呢一步唔可以留空**：留空就等於全部 USB 都當成 OTG CDC，S3／C3 的
        // USJ 會靜靜消失（2026-11-17 P4 實測：wiring 寫 usj-fs，link 仍然 kind=cdc）。
        if (usb_family) {
            // index 就是 USB.list index；舊檔另外寫 "usb":N 的仍然接受（以它為準）。
            const uint8_t port = (l.usb_port != NC_CFG_USB_PORT_NONE)
                                 ? l.usb_port : l.index;
            const uint8_t hw_kind = nc_cfg_usb_default_kind(port);
            if (hw_kind >= (uint8_t)NC_LINK_KIND_MAX) {
                st->invalid++;      // 這塊板冇這條 USB port → 這條 link 不建立
                continue;
            }
            l.kind = (nc_link_kind_t)hw_kind;
            l.usb_port = port;
        }
        const cJSON *port_top = item(it, "port");
        const cJSON *port_cfg = item(item(it, "cfg"), "port");
        l.port = (uint16_t)get_int(it, "port",
                (uint16_t)get_int(item(it, "cfg"), "port", 0, 0, 65535, st),
                0, 65535, st);
        if (port_top != NULL && port_cfg != NULL &&
            cJSON_IsNumber(port_top) && cJSON_IsNumber(port_cfg) &&
            port_top->valueint != port_cfg->valueint) {
            st->invalid++;      // 兩個寫法同時存在但唔一致：要人決定哪個才對
        }

        const cJSON *ifc = item(it, "iface");
        l.managed = composite || (ifc != NULL) || (item(it, "service") != NULL);
        if (composite) {
            if (!iface_parse(iface_from_kind, &l.iface)) {
                st->invalid++;
                continue;
            }
            if (ifc != NULL) {
                // kind 已經帶 interface；再寫 iface 不可以矛盾
                uint8_t explicit_iface = NC_CFG_IFACE_ANY;
                if (!cJSON_IsString(ifc) || ifc->valuestring == NULL ||
                    !iface_parse(ifc->valuestring, &explicit_iface) ||
                    explicit_iface != l.iface) {
                    st->invalid++;
                    continue;
                }
            }
        } else if (ifc == NULL) {
            l.iface = NC_CFG_IFACE_ANY;
            st->defaulted++;
        } else if (!cJSON_IsString(ifc) || ifc->valuestring == NULL ||
                   !iface_parse(ifc->valuestring, &l.iface)) {
            st->invalid++;
            continue;
        }

        // name 優先序：
        //   1. 有寫非空 name → 用它（太長／型別錯 = invalid）；
        //   2. 冇寫，或寫了空字串 "" → 用自動生成名（格式統一）；
        //   3. 冇 name 又冇 kind → invalid。
        const bool name_given = (nm != NULL && cJSON_IsString(nm) &&
                                 nm->valuestring != NULL && nm->valuestring[0] != '\0');
        if (nm != NULL && !cJSON_IsString(nm)) {
            st->invalid++;
            continue;
        }
        if (name_given) {
            if (strlen(nm->valuestring) >= NC_CFG_NAME_MAX) {
                st->invalid++;
                continue;
            }
            snprintf(l.name, sizeof(l.name), "%s", nm->valuestring);
        } else if (kind_s != NULL) {
            // 冇 name → 由 iface + kind + index 生成（eth_tcp0 / wifi_tcp1 / uart0）。
            // canonical schema 把 kind 與 iface 分開，所以名字也要由兩者夾出來，
            // 否則 routes 寫 eth_tcp1 會對不上。
            const char *base = kind_s;
            char split[NC_CFG_NAME_MAX];
            if (!composite && l.iface != NC_CFG_IFACE_ANY) {
                const char *ifname = nc_cfg_iface_name(l.iface);
                const int m = snprintf(split, sizeof(split), "%s_%s", ifname, base);
                if (m > 0 && (size_t)m < sizeof(split)) {
                    base = split;
                }
            }
            const int n = snprintf(l.name, sizeof(l.name), "%s%u", base,
                                   (unsigned)l.index);
            if (n <= 0 || (size_t)n >= sizeof(l.name)) {
                st->invalid++;
                continue;
            }
            st->defaulted++;
        } else {
            st->invalid++;
            continue;
        }

        const cJSON *mem = item(it, "mem");
        if (mem == NULL) {
            l.mem = NC_CFG_MEM_AUTO;
            st->defaulted++;
        } else if (!cJSON_IsString(mem) || mem->valuestring == NULL ||
                   !mem_parse(mem->valuestring, &l.mem)) {
            st->invalid++;
            continue;
        }

        const cJSON *svc = item(it, "service");
        if (svc == NULL) {
            l.service = (l.kind == NC_LINK_HTTP) ? NC_CFG_SVC_WEB : NC_CFG_SVC_NC4;
            st->defaulted++;
        } else if (!cJSON_IsString(svc) || svc->valuestring == NULL ||
                   !service_parse(svc->valuestring, &l.service)) {
            st->invalid++;
            continue;
        }

        nc_cfg_rx_default(l.kind, &l.rx);
        // canonical：rx 直接在 link 下面；舊格式在 cfg.rx。兩者都有時以 link 為準。
        const cJSON *rx = item(it, "rx");
        if (rx == NULL) {
            rx = item(item(it, "cfg"), "rx");
        }
        if (rx == NULL) {
            st->defaulted++;    // 只寫 name/kind → rx 用該 kind 的量測預設
        } else if (!cJSON_IsObject(rx)) {
            st->invalid++;
        } else {
            uint16_t v;
            if (rx_take(rx, "region", 64, NC_CFG_REGION_MAX, &v, st)) {
                l.rx.region = v;
                l.rx_mask |= NC_CFG_RX_REGION;
            }
            if (rx_take(rx, "chunk", 16, NC_CFG_REGION_MAX, &v, st)) {
                l.rx.chunk = v;
                l.rx_mask |= NC_CFG_RX_CHUNK;
            }
            if (rx_take(rx, "budget", 1, 64, &v, st)) {
                l.rx.budget = (uint8_t)v;
                l.rx_mask |= NC_CFG_RX_BUDGET;
            }
            if (rx_take(rx, "slots", 1, 16, &v, st)) {
                l.rx.slots = (uint8_t)v;
                l.rx_mask |= NC_CFG_RX_SLOTS;
            }
            if (rx_take(rx, "slot_size", 16, NC_CFG_REGION_MAX, &v, st)) {
                l.rx.slot_size = v;
                l.rx_mask |= NC_CFG_RX_SLOT_SIZE;
            }
            // chunk 大過一格沒有意義：PUSH 一次只搬一格
            if (l.rx.chunk > l.rx.slot_size) {
                l.rx.chunk = l.rx.slot_size;
            }
        }

        out->links[out->n_links++] = l;
    }
}

static void parse_routes(const cJSON *root, nc_system_cfg_t *out, nc_cfg_stat_t *st)
{
    const cJSON *arr = item(item(root, "nc4"), "routes");
    if (arr == NULL) {
        st->defaulted++;
        return;
    }
    if (!cJSON_IsArray(arr)) {
        st->invalid++;
        return;
    }

    out->n_routes = 0;
    const cJSON *it = NULL;
    cJSON_ArrayForEach(it, arr) {
        if (out->n_routes >= NC_CFG_MAX_ROUTES) {
            st->invalid++;
            break;
        }
        nc_route_cfg_t r;
        memset(&r, 0, sizeof(r));

        const cJSON *in = item(it, "in");
        if (!cJSON_IsString(in) || in->valuestring == NULL || in->valuestring[0] == '\0' ||
            strlen(in->valuestring) >= NC_CFG_NAME_MAX) {
            st->invalid++;
            continue;
        }
        snprintf(r.in, sizeof(r.in), "%s", in->valuestring);

        const cJSON *outs = item(it, "out");
        if (outs == NULL) {
            st->defaulted++;    // 冇 out = 丟棄（合法）
        } else if (!cJSON_IsArray(outs)) {
            st->invalid++;
        } else {
            const cJSON *o = NULL;
            cJSON_ArrayForEach(o, outs) {
                if (r.n_out >= NC_CFG_MAX_OUT) {
                    st->invalid++;   // 超出上限：多的丟掉（會記錄）
                    break;
                }
                if (!cJSON_IsString(o) || o->valuestring == NULL ||
                    strlen(o->valuestring) >= NC_CFG_NAME_MAX) {
                    st->invalid++;
                    continue;
                }
                snprintf(r.out[r.n_out], sizeof(r.out[0]), "%s", o->valuestring);
                r.n_out++;
            }
        }

        out->routes[out->n_routes++] = r;
    }
}

// ───────────────────────── hardware ─────────────────────────
// 每一段一個函式，apply_hardware 只負責「按段叫」；加一段 = 加一個函式 + 一行。
// 起點是 generated 的 nc_port.c（build 時由 wiring.json 編成），所以「缺席 = 用板級預設」；
// 這裡只做用戶 JSON 的逐欄位覆蓋，不再需要另一張 preset 表。

// ETH：{ "ETH": {"enable":1,"driver":"rmii|spi","phy_type":"IP101","phy_addr":1,
//                 "GPIO":{"mdc":31,"mdio":52,"ref_clk":50,
//                         "spi":0,"cs":13,"rst":14,"int":15}} }
// GPIO 可以 nested（舊 Network.lan.GPIO 寫法）或 flat（舊 hardware.json）；
// nested 優先。SPI 的 GPIO.spi 是 spi_list 的 index，不是 pin。
static int eth_gpio_int(const cJSON *o, const cJSON *gpio, const char *key,
                        int def, nc_cfg_stat_t *st)
{
    return get_int(cJSON_IsObject(gpio) ? gpio : o, key, def, -1, NC_CFG_GPIO_MAX, st);
}

// ETH（RMII）：{ "ETH": {"enable":1,"mdc":31,"mdio":52,"ref_clk":50,
//                        "phy_type":"IP101","phy_addr":1} }
// spi / cs / rst / int 是 SPI 接線的 PHY 用的欄位；spi 是 spi_list index。
static void apply_eth(const cJSON *root, nc_hardware_cfg_t *out, nc_cfg_stat_t *st)
{
    nc_eth_cfg_t *e = &out->eth;
    const cJSON *o = item(root, "ETH");
    if (o == NULL) {
        st->defaulted++;        // 缺整段 → present 保持 0（呼叫端用內建腳位）
        return;
    }
    if (!cJSON_IsObject(o)) {
        st->invalid++;          // 型別錯一樣當「冇講」，唔會變成「關閉」
        return;
    }
    e->present = true;          // 有寫就算數 —— 即使 enable=0（明確關閉）
    static const char *const keys[] = {
        "enable", "driver", "GPIO", "mdc", "mdio", "ref_clk", "phy_type", "phy_addr",
        "bus", "spi", "cs", "rst", "int", "_comment",
    };
    note_unknown(o, keys, sizeof(keys) / sizeof(keys[0]), st);

    e->enable   = get_bool(o, "enable", false, st);

    // driver：RMII（預設，內建 EMAC）或 SPI（W5500 類；driver 未實作）。
    // 寫錯值 → 回 RMII + invalid，不會靜靜當成 SPI。
    {
        char drv[8];
        get_str(o, "driver", drv, sizeof(drv), "rmii", st);
        if (strcasecmp(drv, "rmii") == 0) {
            e->driver = NC_ETH_DRIVER_RMII;
        } else if (strcasecmp(drv, "spi") == 0 || strcasecmp(drv, "w5500") == 0) {
            e->driver = NC_ETH_DRIVER_SPI;
        } else {
            st->invalid++;
            e->driver = NC_ETH_DRIVER_RMII;
        }
    }

    const cJSON *gpio = item(o, "GPIO");
    e->mdc      = (int8_t)eth_gpio_int(o, gpio, "mdc", -1, st);
    e->mdio     = (int8_t)eth_gpio_int(o, gpio, "mdio", -1, st);
    e->ref_clk  = (int8_t)eth_gpio_int(o, gpio, "ref_clk", -1, st);
    // GPIO.spi = spi_list index；亦接受舊 flat "spi"／"bus" 作兼容。
    if (cJSON_IsObject(gpio)) {
        e->spi_idx = (int8_t)get_int(gpio, "spi", -1, -1, 8, st);
    } else {
        int idx = get_int(o, "spi", -1, -1, 8, st);
        if (idx < 0) {
            idx = get_int(o, "bus", -1, -1, 8, st);
        }
        e->spi_idx = (int8_t)idx;
    }
    e->cs       = (int8_t)eth_gpio_int(o, gpio, "cs", -1, st);
    e->rst      = (int8_t)eth_gpio_int(o, gpio, "rst", -1, st);
    e->int_pin  = (int8_t)eth_gpio_int(o, gpio, "int", -1, st);
    // SPI 未用 phy_addr → -1；RMII 預設 1。
    e->phy_addr = (int8_t)get_int(o, "phy_addr",
                                 e->driver == NC_ETH_DRIVER_SPI ? -1 : 1, -1, 31, st);
    {
        char phy[NC_CFG_PHY_NAME_MAX];
        get_str(o, "phy_type", phy, sizeof(phy), "IP101", st);
        if (!phy_parse(phy, &e->phy_type)) {
            st->invalid++;
            e->phy_type = NC_CFG_PHY_GENERIC;
        }
    }
}

// SDIO：{ "SDIO": { "enable":1, "list":[ {"freq":40000000,"width":4,
//                   "GPIO":{"sck":7,"cmd":6,"data":[15,16,4,5]}} ] } }
static void apply_sdio(const cJSON *root, nc_hardware_cfg_t *out, nc_cfg_stat_t *st)
{
    const cJSON *sdio = item(root, "SDIO");
    if (sdio == NULL) {
        st->defaulted++;
        return;
    }
    if (!cJSON_IsObject(sdio)) {
        st->invalid++;
        return;
    }
    out->n_sdio = 0;
    if (!get_bool(sdio, "enable", false, st)) {
        return;
    }
    const cJSON *list = item(sdio, "list");
    if (!cJSON_IsArray(list)) {
        st->invalid++;
        return;
    }
    const cJSON *it = NULL;
    cJSON_ArrayForEach(it, list) {
        if (out->n_sdio >= NC_CFG_MAX_SDIO) {
            st->invalid++;
            break;
        }
        nc_sdio_cfg_t e;
        memset(&e, 0, sizeof(e));
        e.enable  = true;
        e.freq_hz = (uint32_t)get_int(it, "freq", 40000000, 100000, 80000000, st);
        e.width   = (uint8_t)get_int(it, "width", 4, 1, 4, st);
        const cJSON *g = item(it, "GPIO");
        e.clk = (int8_t)get_int(g, "sck", -1, -1, NC_CFG_GPIO_MAX, st);
        e.cmd = (int8_t)get_int(g, "cmd", -1, -1, NC_CFG_GPIO_MAX, st);
        const cJSON *arr = item(g, "data");
        for (int i = 0; i < 4; i++) {
            const cJSON *v = cJSON_IsArray(arr) ? cJSON_GetArrayItem(arr, i) : NULL;
            e.d[i] = (cJSON_IsNumber(v) && v->valueint >= 0 && v->valueint <= NC_CFG_GPIO_MAX)
                         ? (int8_t)v->valueint : -1;
        }
        out->sdio[out->n_sdio++] = e;
    }
}

// PIN：只有 enable 時才建立；GPIO null 跳過。
static void apply_pin(const cJSON *root, nc_hardware_cfg_t *out, nc_cfg_stat_t *st)
{
    const cJSON *pin = item(root, "PIN");
    if (pin == NULL) {
        st->defaulted++;
        return;
    }
    if (!cJSON_IsObject(pin)) {
        st->invalid++;
        return;
    }
    // 有寫 list 就以它為準（同 SDIO／SPI 一致）。以前只在 enable=0 才清，
    // enable=1 會 append 落 generated 預設 → 同一支腳 claim 兩次（2026-11-29
    // Control-Panel-F 第一次 enable PIN 段就撞到：hwcheck 12 條、GPIO conflict）。
    out->n_pin = 0;
    if (!get_bool(pin, "enable", false, st)) {
        return;
    }
    const cJSON *list = item(pin, "list");
    if (!cJSON_IsArray(list)) {
        st->defaulted++;
        return;
    }
    const cJSON *it = NULL;
    cJSON_ArrayForEach(it, list) {
        if (out->n_pin >= NC_CFG_MAX_PIN) {
            st->invalid++;
            break;
        }
        const int8_t pinno = get_pin_opt(it, "GPIO", st);
        if (pinno < 0) {
            continue;
        }
        nc_pin_cfg_t e;
        memset(&e, 0, sizeof(e));
        e.pin = pinno;
        char mode[8];
        get_str(it, "mode", mode, sizeof(mode), "OUT", st);
        e.mode = (strcasecmp(mode, "IN") == 0) ? 1u : 0u;
        char pull[8];
        get_str(it, "pull", pull, sizeof(pull), "NONE", st);
        e.pull = (strcasecmp(pull, "UP") == 0) ? 1u :
                 (strcasecmp(pull, "DOWN") == 0) ? 2u : 0u;
        e.initial = (uint8_t)get_int(it, "initial", 0, 0, 1, st);
        get_str(it, "label", e.label, sizeof(e.label), "", st);
        out->pin[out->n_pin++] = e;
    }
}

// PWM：LEDC。enable=0 → 保留 0 條；有 enable 才逐條建立。
static void apply_pwm(const cJSON *root, nc_hardware_cfg_t *out, nc_cfg_stat_t *st)
{
    const cJSON *pwm = item(root, "PWM");
    if (pwm == NULL) {
        st->defaulted++;
        return;
    }
    if (!cJSON_IsObject(pwm)) {
        st->invalid++;
        return;
    }
    out->n_pwm = 0;     // 有寫 list 就以它為準（同 SDIO／SPI／PIN 一致）
    if (!get_bool(pwm, "enable", false, st)) {
        return;
    }
    const cJSON *list = item(pwm, "list");
    if (!cJSON_IsArray(list)) {
        st->defaulted++;
        return;
    }
    const cJSON *it = NULL;
    cJSON_ArrayForEach(it, list) {
        if (out->n_pwm >= NC_CFG_MAX_PWM) {
            st->invalid++;
            break;
        }
        const int8_t pin = get_pin_opt(it, "GPIO", st);
        if (pin < 0) {
            continue;
        }
        nc_pwm_cfg_t e;
        memset(&e, 0, sizeof(e));
        e.pin = pin;
        e.freq_hz = (uint32_t)get_int(it, "freq", 1000, 1, 40000000, st);
        e.resolution_bits = (uint8_t)get_int(it, "resolution", 12, 1, 14, st);
        const uint32_t max_duty = (1u << e.resolution_bits) - 1u;
        e.duty = (uint16_t)get_int(it, "duty", 0, 0, (int32_t)max_duty, st);
        // 2026-12-22：新 canon 係 d_stay（對齊 LED 系列／mpy dStay）；舊 dStay 仍然接受。
        e.d_stay = (uint16_t)get_int(it, (item(it, "d_stay") != NULL) ? "d_stay" : "dStay",
                                     0, 0, (int32_t)max_duty, st);
        get_str(it, "label", e.label, sizeof(e.label), "", st);
        out->pwm[out->n_pwm++] = e;
    }
}

// UART：照舊專案；en >= 0 = RS485 DE 腳。
static void apply_uart(const cJSON *root, nc_hardware_cfg_t *out, nc_cfg_stat_t *st)
{
    const cJSON *uart = item(root, "UART");
    if (uart == NULL) {
        st->defaulted++;
        return;
    }
    if (!cJSON_IsObject(uart)) {
        st->invalid++;
        return;
    }
    out->n_uart = 0;    // 有寫 list 就以它為準（同 SDIO／SPI／PIN 一致）
    if (!get_bool(uart, "enable", false, st)) {
        return;
    }
    const cJSON *list = item(uart, "list");
    if (!cJSON_IsArray(list)) {
        st->defaulted++;
        return;
    }
    const cJSON *it = NULL;
    cJSON_ArrayForEach(it, list) {
        if (out->n_uart >= NC_CFG_MAX_UART) {
            st->invalid++;
            break;
        }
        const cJSON *g = item(it, "GPIO");
        if (!cJSON_IsObject(g)) {
            st->invalid++;
            continue;
        }
        nc_uart_cfg_t e;
        memset(&e, 0, sizeof(e));
        e.enable = true;
        e.id = (uint8_t)get_int(it, "id", 1, 0, 2, st);
        // 協定／設定的真正預設 = 9600（最保守）；一般部署通常寫 115200。
        // 特殊情況（大批資料傳輸前）由用戶手動把 baudrate 調高，唔關協議事。
        e.baud = (uint32_t)get_int(it, "baudrate", 9600, 300, 5000000, st);
        e.rxbuf = (uint32_t)get_int(it, "rxbuf", 16384, 256, 65536, st);
        e.txbuf = (uint32_t)get_int(it, "txbuf", 16384, 256, 65536, st);
        e.tx = get_pin_opt(g, "tx", st);
        e.rx = get_pin_opt(g, "rx", st);
        e.en = get_pin_opt(g, "en", st);
        e.en_settle_ms = (uint16_t)get_int(it, "en_settle_ms", 1, 0, 1000, st);
        e.loopback = get_bool(it, "loopback", false, st);
        e.open_drain = get_bool(it, "open_drain", false, st);
        e.invert_tx = get_bool(it, "invert_tx", false, st);
        e.invert_rx = get_bool(it, "invert_rx", false, st);
        if (e.tx < 0 || e.rx < 0) {
            st->defaulted++;     // 未接線 → 這條不建立
            continue;
        }
        // 單線半雙工（2026-11-30）：tx == rx 合法（IDF 對同一支腳同時 route TX/RX
        // 有專門的 GPIO matrix 處理）。open_drain 令 idle 靠外部 pull-up。
        //
        // 2026-11-30 用家要求：以前呢三個 key 從來唔寫（靠預設 0），但單線半雙工
        // 同 MOSFET 反相係「寫錯就完全唔通」的設定。未寫就出黃色警告，唔好靜靜
        // 食預設——尤其 invert_tx：AO3400 把 TX 反相，冇 1 就收唔到。
        const unsigned uidx = (unsigned)out->n_uart;
        if (item(it, "baudrate") == NULL) {
            ESP_LOGW(TAG, "UART[%u]：冇寫 baudrate → 用預設 9600（通常會寫 115200；"
                          "大批傳輸可以手動調高）；只認 \"baudrate\"，\"baud\" 會被忽略", uidx);
        }
        if (item(it, "invert_tx") == NULL && item(it, "invert_rx") == NULL) {
            ESP_LOGW(TAG, "UART[%u]：冇寫 invert_tx/invert_rx → 預設 0；如果硬體有反相 "
                          "（AO3400 等 MOSFET 單線）要 invert_tx=1，否則完全收唔到", uidx);
        }
        if (e.tx == e.rx && !e.open_drain) {
            ESP_LOGW(TAG, "UART[%u]：單線半雙工（tx==rx）但 open_drain=0；idle 要靠外部 "
                          "pull-up（量 idle 應 3.3V），否則線可能浮空", uidx);
        }
        if (e.open_drain && e.tx != e.rx) {
            ESP_LOGW(TAG, "UART[%u]：open_drain=1 但 tx(%d) != rx(%d)——單線半雙工通常"
                          " tx==rx（同一支腳）；照開，但兩支腳要外部並埋",
                     (unsigned)(out->n_uart), (int)e.tx, (int)e.rx);
        }
        out->uart[out->n_uart++] = e;
    }
}

// I80（LCD_CAM 8080）：腳位的唯一 runtime 出處。
// 原形狀 {enable, list:[{data[],wr,dc,cs,freq}]}；2026-12-22 esp_lcd 路已移除 →
// drv_i80 只剩自家直驅版：data 保持稀疏（只 route 有效腳），wr／dc／cs 有登記才用，
// 唔會由安全池自動補 dummy 腳。
// I80：燈鏈也是用這個（兩者都是 8／16 條 data＋WR＋DC）。esp_lcd 的 i80 bus 一定要齊，
// tft_dc 提供，燈鏈直接寫這裡）。**bus_width 由有效腳數推出**（8／16）——
static void apply_i80(const cJSON *root, nc_hardware_cfg_t *out, nc_cfg_stat_t *st)
{
    const cJSON *i80 = item(root, "I80");
    if (i80 == NULL) {
        st->defaulted++;
        return;                  // 段缺失 → 保留 generated 預設（nc_port.c）
    }
    if (!cJSON_IsObject(i80)) {
        st->invalid++;
        return;
    }
    if (!get_bool(i80, "enable", false, st)) {
        out->n_i80 = 0;
        return;
    }
    const cJSON *list = item(i80, "list");
    if (!cJSON_IsArray(list)) {
        st->defaulted++;
        return;
    }
    out->n_i80 = 0;
    const cJSON *it = NULL;
    cJSON_ArrayForEach(it, list) {
        if (out->n_i80 >= NC_CFG_MAX_I80) {
            st->invalid++;
            break;
        }
        const cJSON *data = item(it, "data");
        if (!cJSON_IsArray(data)) {
            st->invalid++;
            continue;
        }
        nc_i80_cfg_t e;
        memset(&e, 0, sizeof(e));
        // 稀疏語義（2026-11-26）：元素 >=0 = 真的接燈；<0（-1）= 未用。
        // `[14]`、`[14,-1,-1,…]`、`[14,38,39,…]` 都受理。
        int used[NC_CFG_I80_DATA_MAX];
        int n_used = 0;
        const cJSON *d = NULL;
        cJSON_ArrayForEach(d, data) {
            if (n_used >= NC_CFG_I80_DATA_MAX) {
                st->invalid++;
                break;
            }
            if (!cJSON_IsNumber(d)) {
                st->invalid++;
                continue;
            }
            const int v = d->valueint;
            if (v < 0) {
                continue;                    // -1（或任何負數）= 未用，唔算錯
            }
            if (v > NC_CFG_GPIO_MAX) {
                st->invalid++;
                continue;
            }
            used[n_used++] = v;
        }
        if (n_used == 0) {
            st->invalid++;                   // 一支有效腳都冇 → 唔建立
            continue;
        }
        // 自動決定寬度：<=8 條有效線 → 8-bit；9..16 → 16-bit。
        const uint8_t width = (n_used <= 8) ? 8u : 16u;
        e.bus_width = width;
        e.n_data = width;
        e.n_used = (uint8_t)n_used;
        for (uint8_t i = 0; i < width; i++) {
            e.data[i] = (i < n_used) ? (int8_t)used[i] : (int8_t)-1;
        }
        e.wr = get_pin_opt(it, "wr", st);
        e.dc = get_pin_opt(it, "dc", st);
        e.cs = get_pin_opt(it, "cs", st);
        // data 保持稀疏（>=n_used 是 -1），wr／dc／cs「有登記才生效」：
        // 有登記（>=0）才 route；LED lane 模式可以唔寫 wr／dc。
        // （2026-12-22：esp_lcd 版及佢嘅自動補 dummy 腳邏輯已刪。）
        e.enable = true;
        e.freq_hz = (uint32_t)get_int(it, "freq", 80000000, 1000000, 80000000, st);
        out->i80[out->n_i80++] = e;
    }
}

// ENC：旋轉編碼器（A/B）＋旋鈕按鍵（confirm）＋返回鍵（back）。2026-12-06 型別化。
static void apply_enc(const cJSON *root, nc_hardware_cfg_t *out, nc_cfg_stat_t *st)
{
    out->n_enc = 0;
    const cJSON *enc = item(root, "ENC");
    if (enc == NULL) {
        st->defaulted++;
        return;
    }
    if (!cJSON_IsObject(enc)) {
        st->invalid++;
        return;
    }
    if (!get_bool(enc, "enable", false, st)) {
        return;
    }
    const cJSON *list = item(enc, "list");
    if (!cJSON_IsArray(list)) {
        st->defaulted++;
        return;
    }
    const cJSON *it = NULL;
    cJSON_ArrayForEach(it, list) {
        if (out->n_enc >= NC_CFG_MAX_ENC) {
            st->invalid++;
            break;
        }
        const cJSON *g = item(it, "GPIO");
        if (!cJSON_IsObject(g)) {
            st->invalid++;
            continue;
        }
        const int8_t a = get_pin_opt(g, "a", st);
        const int8_t b = get_pin_opt(g, "b", st);
        if (a < 0 || b < 0 || a == b) {
            st->invalid++;
            ESP_LOGW(TAG, "hardware.json ENC：A=%d／B=%d 無效", a, b);
            continue;
        }
        nc_enc_cfg_t e;
        memset(&e, 0, sizeof(e));
        e.enable = true;
        e.a = a;
        e.b = b;
        e.confirm = get_pin_opt(g, "confirm", st);
        e.back = get_pin_opt(g, "back", st);
        e.invert = get_bool(it, "invert", false, st) ? 1 : 0;
        // phases：PCNT 硬件倍率，只收 1／2／4（3 冇意義）。預設 4＝每個正交 edge 都計。
        int32_t phases = get_int(it, "phases", 4, 1, 4, st);
        if (phases != 1 && phases != 2 && phases != 4) {
            st->invalid++;
            phases = 4;
        }
        e.phases = (uint8_t)phases;
        // steps：幾個 count 算一步；冇寫就等於 phases（＝每格一步）。
        e.steps = (uint8_t)get_int(it, "steps", phases, 1, 4, st);
        e.filter_ns = (uint32_t)get_int(it, "filter_ns", 1000, 0,
                                        (int32_t)NC_ENC_FILTER_NS_MAX, st);
        out->enc[out->n_enc++] = e;
        ESP_LOGI(TAG, "hardware.json ENC[%u]：A=%d B=%d confirm=%d back=%d%s "
                 "(PCNT phases=%u steps=%u filter=%u ns)",
                 (unsigned)(out->n_enc - 1), a, b, e.confirm, e.back,
                 e.invert ? " inverted" : "", (unsigned)e.phases,
                 (unsigned)e.steps, (unsigned)e.filter_ns);
    }
}

// SPI：時脈式燈鏈（WS2801／APA102）與面板。miso 未接 = -1。
static void apply_spi(const cJSON *root, nc_hardware_cfg_t *out, nc_cfg_stat_t *st)
{
    const cJSON *spi = item(root, "SPI");
    if (spi == NULL) {
        st->defaulted++;
        return;
    }
    if (!cJSON_IsObject(spi)) {
        st->invalid++;
        return;
    }
    if (!get_bool(spi, "enable", false, st)) {
        out->n_spi = 0;
        return;
    }
    const cJSON *list = item(spi, "list");
    if (!cJSON_IsArray(list)) {
        st->defaulted++;
        return;
    }
    out->n_spi = 0;
    const cJSON *it = NULL;
    cJSON_ArrayForEach(it, list) {
        if (out->n_spi >= NC_CFG_MAX_SPI) {
            st->invalid++;
            break;
        }
        const cJSON *g = item(it, "GPIO");
        if (!cJSON_IsObject(g)) {
            st->invalid++;
            continue;
        }
        nc_spi_cfg_t e;
        memset(&e, 0, sizeof(e));
        for (int i = 0; i < NC_CFG_SPI_DATA_MAX; i++) {
            e.data[i] = -1;
        }
        e.sck = get_pin_opt(g, "sck", st);
        e.miso = get_pin_opt(g, "miso", st);
        e.mosi = get_pin_opt(g, "mosi", st);

        // 2026-12-05：GPIO.data[] 長度＝線寬（1/2/4/8）。舊 writing 只有 mosi → 1 條。
        uint8_t n_data = 0;
        const cJSON *data = item(g, "data");
        if (cJSON_IsArray(data)) {
            const cJSON *v = NULL;
            cJSON_ArrayForEach(v, data) {
                if (n_data >= NC_CFG_SPI_DATA_MAX) {
                    st->invalid++;
                    break;
                }
                if (!cJSON_IsNumber(v) || v->valueint < 0 || v->valueint > NC_CFG_GPIO_MAX) {
                    st->invalid++;
                    continue;
                }
                e.data[n_data++] = (int8_t)v->valueint;
            }
        }
        if (n_data == 0 && e.mosi >= 0) {
            e.data[0] = e.mosi;
            n_data = 1;
        }
        if (n_data > 0) {
            e.mosi = e.data[0];   // mosi 係 data[0] 的別名
        }
        if (e.sck < 0 || e.mosi < 0 ||
            (n_data != 1 && n_data != 2 && n_data != 4 && n_data != 8)) {
            st->defaulted++;
            continue;
        }
        e.n_data = n_data;
        e.host = (int8_t)get_int(it, "host", -1, -1, 2, st);
        e.enable = true;
        e.baud = (uint32_t)get_int(it, "baudrate", 80000000, 100000, 80000000, st);
        e.phase = (uint8_t)get_int(it, "phase", 0, 0, 1, st);
        e.polarity = (uint8_t)get_int(it, "polarity", 0, 0, 1, st);
        out->spi[out->n_spi++] = e;
    }
}

// I2C：master bus（2026-12-22 typed）。list index 就係 bus；舊 mpy 的 id 唔另存。
// GPIO{sda,scl} 都只可以喺 hardware 層；null／未填 = 唔建立這條 bus（defaulted）。
static void apply_i2c(const cJSON *root, nc_hardware_cfg_t *out, nc_cfg_stat_t *st)
{
    const cJSON *i2c = item(root, "I2C");
    if (i2c == NULL) {
        st->defaulted++;
        return;
    }
    if (!cJSON_IsObject(i2c)) {
        st->invalid++;
        return;
    }
    out->n_i2c = 0;
    if (!get_bool(i2c, "enable", false, st)) {
        return;
    }
    const cJSON *list = item(i2c, "list");
    if (!cJSON_IsArray(list)) {
        st->defaulted++;
        return;
    }
    const cJSON *it = NULL;
    cJSON_ArrayForEach(it, list) {
        if (out->n_i2c >= NC_CFG_MAX_I2C) {
            st->invalid++;
            break;
        }
        const cJSON *g = item(it, "GPIO");
        if (!cJSON_IsObject(g)) {
            st->invalid++;
            continue;
        }
        nc_i2c_cfg_t e;
        memset(&e, 0, sizeof(e));
        e.sda = get_pin_opt(g, "sda", st);
        e.scl = get_pin_opt(g, "scl", st);
        if (e.sda < 0 || e.scl < 0 || e.sda == e.scl) {
            st->defaulted++;             // 未接／同一支腳 → 這條 bus 不建立
            continue;
        }
        e.freq_hz = (uint32_t)get_int(it, "freq", 400000, 10000, 1000000, st);
        e.enable = true;
        out->i2c[out->n_i2c++] = e;
    }
}

// TFT 硬體段（wiring.json）：面板掛喺邊條 SPI bus、CS／DC／RST／BL 腳。
// 腳位只在 hardware 層；driver.json 的 TFT 段只放 profile／尺寸／rotation。
static void apply_tft_hw(const cJSON *root, nc_hardware_cfg_t *out, nc_cfg_stat_t *st)
{
    memset(&out->tft, 0, sizeof(out->tft));
    out->tft.bus_kind = NC_TFT_BUS_SPI;
    out->tft.bus = -1;
    out->tft.cs = -1;
    out->tft.dc = -1;
    out->tft.rst = -1;
    out->tft.bl = -1;

    const cJSON *t = item(root, "TFT");
    if (t == NULL) {
        st->defaulted++;
        return;
    }
    if (!cJSON_IsObject(t)) {
        st->invalid++;
        return;
    }
    if (!get_bool(t, "enable", false, st)) {
        return;
    }

    int8_t bus = -1;
    uint8_t bus_kind = NC_TFT_BUS_SPI;
    const cJSON *b = item(t, "bus");
    if (cJSON_IsObject(b)) {
        const cJSON *ty = item(b, "type");
        const cJSON *ix = item(b, "index");
        if (!cJSON_IsString(ty) || !cJSON_IsNumber(ix)) {
            st->invalid++;
            return;
        }
        if (strcmp(ty->valuestring, "spi") == 0) {
            bus_kind = NC_TFT_BUS_SPI;
        } else if (strcmp(ty->valuestring, "i80") == 0) {
            bus_kind = NC_TFT_BUS_I80;
        } else {
            st->invalid++;
            ESP_LOGW(TAG, "hardware.json TFT.bus.type=%s 只支援 spi／i80", ty->valuestring);
            return;
        }
        bus = (int8_t)ix->valueint;
    } else {
        st->defaulted++;
        return;
    }

    const cJSON *g = item(t, "GPIO");
    if (!cJSON_IsObject(g)) {
        st->invalid++;
        return;
    }
    const int8_t cs = get_pin_opt(g, "cs", st);
    const int8_t dc = get_pin_opt(g, "dc", st);
    const int8_t rst = get_pin_opt(g, "rst", st);
    const int8_t bl = get_pin_opt(g, "bl", st);
    if (cs < 0 || bus < 0) {
        st->invalid++;
        ESP_LOGW(TAG, "hardware.json TFT：bus=%d／cs=%d 無效", bus, cs);
        return;
    }
    if (bus_kind == NC_TFT_BUS_SPI) {
        if (bus >= out->n_spi) {
            st->invalid++;
            ESP_LOGW(TAG, "hardware.json TFT：bus=%d 指唔到 SPI.list（%u 條）",
                     bus, (unsigned)out->n_spi);
            return;
        }
    } else {
        if (bus >= out->n_i80) {
            st->invalid++;
            ESP_LOGW(TAG, "hardware.json TFT：bus=%d 指唔到 I80.list（%u 條）",
                     bus, (unsigned)out->n_i80);
            return;
        }
        const nc_i80_cfg_t *i80 = &out->i80[bus];
        if (!i80->enable || i80->n_data < 8 || i80->wr < 0 || i80->dc < 0) {
            st->invalid++;
            ESP_LOGW(TAG, "hardware.json TFT：I80.list[%d] 未齊（enable/data>=8/wr/dc）", bus);
            return;
        }
    }
    out->tft.enable = true;
    out->tft.bus_kind = bus_kind;
    out->tft.bus = bus;
    out->tft.cs = cs;
    out->tft.dc = dc;
    out->tft.rst = rst;
    out->tft.bl = bl;
}

// RMT：單線歸零碼（WS2812 家族）／遙控／IR。腳位只在 hardware 層；
// driver.json 用 bus:{type:"rmt",index:N} 引用。每個 list item 一條通道。
// 2026-12-03 型別化：之前 schema 已有 rmt0..7（hardware.json:RMT.list[N].*），
// 但 firmware 冇 parse —— 改 enable=1 係靜靜冇效（違反鐵律 9）。
static void apply_rmt(const cJSON *root, nc_hardware_cfg_t *out, nc_cfg_stat_t *st)
{
    const cJSON *rmt = item(root, "RMT");
    if (rmt == NULL) {
        st->defaulted++;
        return;
    }
    if (!cJSON_IsObject(rmt)) {
        st->invalid++;
        return;
    }
    if (!get_bool(rmt, "enable", false, st)) {
        out->n_rmt = 0;
        return;
    }
    const cJSON *list = item(rmt, "list");
    if (!cJSON_IsArray(list)) {
        st->defaulted++;
        return;
    }
    out->n_rmt = 0;
    const cJSON *it = NULL;
    cJSON_ArrayForEach(it, list) {
        if (out->n_rmt >= NC_CFG_MAX_RMT) {
            st->invalid++;
            break;
        }
        nc_rmt_cfg_t e;
        memset(&e, 0, sizeof(e));
        e.gpio = get_pin_opt(it, "gpio", st);
        if (e.gpio < 0) {
            st->defaulted++;         // 未接線：同 I80／SPI 一樣，-1 = 未設定
            continue;
        }
        e.mode = NC_RMT_MODE_TX;
        const cJSON *md = item(it, "mode");
        if (cJSON_IsString(md) && md->valuestring != NULL) {
            if (strcmp(md->valuestring, "rx") == 0) {
                e.mode = NC_RMT_MODE_RX;
            } else if (strcmp(md->valuestring, "tx") != 0) {
                st->invalid++;
                continue;
            }
        }
        // DMA 預設自動（-1）；只有用戶明寫 dma 才當 override。
        e.dma = -1;
        const cJSON *dm = item(it, "dma");
        if (dm != NULL) {
            if (cJSON_IsBool(dm)) {
                e.dma = cJSON_IsTrue(dm) ? 1 : 0;
            } else if (cJSON_IsNumber(dm)) {
                e.dma = (dm->valueint != 0) ? 1 : 0;
            } else {
                st->invalid++;
                continue;
            }
        }
        e.enable = true;
        out->rmt[out->n_rmt++] = e;
    }
}

esp_err_t nc_cfg_apply_hardware(const cJSON *root, nc_hardware_cfg_t *out, nc_cfg_stat_t *st)
{
    if (out == NULL || st == NULL) {
        return ESP_ERR_INVALID_ARG;
    }
    *out = *nc_cfg_defaults_hardware();
    // system / tasks 兩個 apply_* 都有這一行，hardware 以前漏了：boot 路徑的
    // s_hw_stat 是 static 所以看不出來，任何非 static 的呼叫端（host test）拿到的是
    // 未初始化的計數 —— 看起來像「解析出錯」，其實是沒人清過。
    memset(st, 0, sizeof(*st));
    if (root == NULL) {
        st->missing = 1;
        return ESP_OK;
    }
    if (!cJSON_IsObject(root)) {
        st->bad_json = 1;
        return ESP_OK;
    }
    const cJSON *ver = item(root, "version");
    if (ver != NULL && cJSON_IsNumber(ver) && ver->valueint != NC_CFG_SCHEMA_VERSION) {
        st->bad_version = 1;
        return ESP_OK;
    }
    static const char *const root_keys[] = {
        "version", "_comment", "_gpio_convention",
        "ETH", "USB", "PIN", "SPI", "TFT", "I2C", "I80", "UART", "I2S", "PWM", "SDIO",
        "ENC", "XL9555", "RMT",
    };
    note_unknown(root, root_keys, sizeof(root_keys) / sizeof(root_keys[0]), st);

    apply_eth(root, out, st);    // 已型別化的段：改它 = 改行為
    apply_sdio(root, out, st);
    apply_pin(root, out, st);    // GPIO owner 開機套用
    apply_pwm(root, out, st);    // LEDC
    apply_uart(root, out, st);   // UART / RS485
    apply_i80(root, out, st);    // I80（LCD／燈鏈）：2026-11-24 起真的生效
    apply_enc(root, out, st);    // ENC（旋鈕／按鍵）：2026-12-06 型別化
    apply_spi(root, out, st);    // SPI（時脈式燈鏈／面板）
    apply_i2c(root, out, st);    // I2C master bus（PCA9685／IMU 等）：2026-12-22 起真的生效
    apply_tft_hw(root, out, st);  // TFT 面板硬體（bus ref＋CS/DC/RST/BL）
    apply_rmt(root, out, st);    // RMT（歸零碼燈鏈／IR）：2026-12-03 起真的生效
    // 未型別化的段（I2S／XL9555／USB）雖然喺 root_keys 內（唔計 unknown），
    // 但 firmware 冇對應 struct／driver：用家寫 enable=1 會**靜靜失效**。
    // 鐵律「唔可以靜靜失效」→ 逐段大聲講（每段最多一次，boot 一次）。
    // 2026-12-22：I2C 已 typed（apply_i2c）＋ drv_i2c，唔再喺呢張清單。
    static const char *const untyped[] = { "I2S", "XL9555", "USB" };
    for (size_t i = 0; i < sizeof(untyped) / sizeof(untyped[0]); i++) {
        const cJSON *sec = item(root, untyped[i]);
        if (sec == NULL || !cJSON_IsObject(sec)) {
            continue;
        }
        const cJSON *en = item(sec, "enable");
        const bool on = (en != NULL) &&
                        ((cJSON_IsBool(en) && cJSON_IsTrue(en)) ||
                         (cJSON_IsNumber(en) && en->valueint != 0));
        if (on) {
            ESP_LOGW(TAG, "hardware.json 的 %s 段未型別化／未有 driver → enable=1 "
                          "會被忽略（要加型別＋driver）", untyped[i]);
        }
    }
    return ESP_OK;
}

// SD 卡**不在這一層**：它是一條匯流排上的裝置，enable／腳位／頻率／寬度全部由
// hardware.json 的 SDIO 決定（跟 ETH 一樣只出現一次）。掛載點固定 /sd。
// 以前 system.json 有一份 { enable, bus:{type,index} } —— 那是「SPI 與 SDIO 二選一」
// 年代的東西，兩者都係 SD 之後就變成純粹的重複，已刪。

esp_err_t nc_cfg_apply_system(const cJSON *root, nc_system_cfg_t *out, nc_cfg_stat_t *st)
{
    if (out == NULL || st == NULL) {
        return ESP_ERR_INVALID_ARG;
    }
    *out = *nc_cfg_defaults_system();
    memset(st, 0, sizeof(*st));

    if (root == NULL) {
        st->missing = 1;
        return ESP_OK;
    }
    if (!cJSON_IsObject(root)) {
        st->bad_json = 1;
        *out = *nc_cfg_defaults_system();
        return ESP_OK;
    }

    const cJSON *ver = item(root, "version");
    if (ver == NULL) {
        st->defaulted++;            // 冇 version → 當 v1（寬容）
    } else if (!cJSON_IsNumber(ver) || ver->valueint != NC_CFG_SCHEMA_VERSION) {
        st->bad_version = 1;        // 唔識的版本 → 整層用預設
        return ESP_OK;
    }

    static const char *const root_keys[] = {
        "version", "_comment", "cID", "frame_interval_ms", "num_pixels", "nc4",
        "log_debug_mode", "usb",
    };
    note_unknown(root, root_keys, sizeof(root_keys) / sizeof(root_keys[0]), st);

    get_str(root, "cID", out->cid, sizeof(out->cid), "", st);
    out->frame_interval_ms = (uint16_t)get_int(root, "frame_interval_ms", 20, 1, 1000, st);
    out->log_debug_mode = (uint8_t)get_int(root, "log_debug_mode", 0, 0, 1, st);
    out->num_pixels = (uint16_t)get_int(root, "num_pixels", 0, 0, 65535, st);

    // ── usb：執行期開關（編譯期有沒有 USB 由 Kconfig 決定，這裡只決定要不要用）──
    // 缺席 = 跟預設：msc 0（唔交 FAT，CDC 先）、cdc_log 1。
    const cJSON *usb = item(root, "usb");
    if (usb != NULL) {
        if (!cJSON_IsObject(usb)) {
            st->invalid++;
        } else {
            static const char *const usb_keys[] = { "msc", "cdc_log" };
            note_unknown(usb, usb_keys, sizeof(usb_keys) / sizeof(usb_keys[0]), st);
            out->usb_msc = (uint8_t)get_int(usb, "msc", out->usb_msc, 0, 1, st);
            out->usb_cdc_log = (uint8_t)get_int(usb, "cdc_log", out->usb_cdc_log, 0, 1, st);
        }
    }

    const cJSON *nc4 = item(root, "nc4");
    if (nc4 == NULL) {
        st->defaulted++;            // 冇 nc4 → 保留預設的通道與路由
        return ESP_OK;
    }
    if (!cJSON_IsObject(nc4)) {
        st->invalid++;
        return ESP_OK;
    }
    static const char *const nc4_keys[] = { "links", "routes" };
    note_unknown(nc4, nc4_keys, sizeof(nc4_keys) / sizeof(nc4_keys[0]), st);
    // 2026-11-14：nc4.pool 整組移除（small／bulk 冇用戶、forward 改用 nc_buf）。
    // 舊 config 見到唔好壞檔：只忽略＋講一句（上面的 note_unknown 已計一筆）。
    if (item(nc4, "pool") != NULL) {
        ESP_LOGW(TAG, "nc4.pool 已移除（2026-11-14）→ 忽略；轉寄用 nc_buf／fwd.cN");
    }

    parse_links(root, out, st);
    parse_routes(root, out, st);
    return ESP_OK;
}

// ───────────────────────── tasks ─────────────────────────

esp_err_t nc_cfg_apply_tasks(const cJSON *root, nc_tasks_cfg_t *out, nc_cfg_stat_t *st)
{
    if (out == NULL || st == NULL) {
        return ESP_ERR_INVALID_ARG;
    }
    *out = *nc_cfg_defaults_tasks();
    memset(st, 0, sizeof(*st));

    if (root == NULL) {
        st->missing = 1;
        return ESP_OK;
    }
    if (!cJSON_IsObject(root)) {
        st->bad_json = 1;
        *out = *nc_cfg_defaults_tasks();
        return ESP_OK;
    }

    const cJSON *ver = item(root, "version");
    if (ver == NULL) {
        st->defaulted++;
    } else if (!cJSON_IsNumber(ver) || ver->valueint != NC_CFG_SCHEMA_VERSION) {
        st->bad_version = 1;
        return ESP_OK;
    }

    static const char *const root_keys[] = { "version", "_comment", "tasks" };
    note_unknown(root, root_keys, sizeof(root_keys) / sizeof(root_keys[0]), st);

    const cJSON *arr = item(root, "tasks");
    if (arr == NULL) {
        st->defaulted++;            // 空 = 全部用固件宣告
        return ESP_OK;
    }
    if (!cJSON_IsArray(arr)) {
        st->invalid++;
        return ESP_OK;
    }

    out->n_tasks = 0;
    const cJSON *it = NULL;
    cJSON_ArrayForEach(it, arr) {
        if (out->n_tasks >= NC_CFG_MAX_TASKS) {
            st->invalid++;
            break;
        }
        nc_task_cfg_t t;
        memset(&t, 0, sizeof(t));

        const cJSON *nm = item(it, "name");
        if (!cJSON_IsString(nm) || nm->valuestring == NULL || nm->valuestring[0] == '\0' ||
            strlen(nm->valuestring) >= NC_CFG_TASK_NAME_MAX) {
            st->invalid++;
            continue;
        }
        snprintf(t.name, sizeof(t.name), "%s", nm->valuestring);

        // level 要分得出「冇寫」同「寫 0」：冇寫 → 用固件宣告的 level。
        // -2 係 project build gate（唔編入 firmware）；runtime 冇 build，只當佢
        // 係普通負數 → slot_will_run() 見 < 0 就唔啟動。-1 留返做普通 runtime 開關。
        const cJSON *lv = item(it, "level");
        if (lv == NULL) {
            st->defaulted++;
        } else if (cJSON_IsNumber(lv) && lv->valueint >= -2 && lv->valueint <= 7) {
            t.level = (int8_t)lv->valueint;
            t.has_level = true;
        } else {
            st->invalid++;      // 型別錯／超範圍 → 當冇寫
        }

        // prio（可選）：冇寫 → 用 loop 宣告值；寫錯型別／超範圍 → 當冇寫。
        // 上界 = NC_CFG_TASK_PRIO_MAX（6）= NC_PRIO_OTHERS_MAX：保留區 7–15
        // 只准核心，config 唔可以搶核心優先級（runtime 仍會再夾一次，縱深防禦）。
        const cJSON *pr = item(it, "prio");
        if (pr == NULL) {
            st->defaulted++;
        } else if (cJSON_IsNumber(pr) && pr->valueint >= 1 &&
                   pr->valueint <= NC_CFG_TASK_PRIO_MAX) {
            t.prio = (uint8_t)pr->valueint;
            t.has_prio = true;
        } else {
            st->invalid++;      // 型別錯／超範圍 → 當冇寫
        }

        // watchdog（可選）：true/false 可覆寫 firmware 的 loop watchdog 預設。
        // 唔寫 → has_watchdog=false → NORMAL/EFFECT 預設 false（見 prepare_loops）。
        const cJSON *wd = item(it, "watchdog");
        if (wd == NULL) {
            st->defaulted++;
        } else if (cJSON_IsBool(wd)) {
            t.has_watchdog = true;
            t.watchdog = cJSON_IsTrue(wd);
        } else {
            st->invalid++;      // 型別錯 → 當冇寫
        }

        const cJSON *af = item(it, "affinity");
        if (af == NULL) {
            st->defaulted++;        // 未設定 = (0,0) = 唔跑
        } else if (!cJSON_IsArray(af) || cJSON_GetArraySize(af) != 2) {
            st->invalid++;
        } else {
            for (int k = 0; k < 2; k++) {
                const cJSON *a = cJSON_GetArrayItem(af, k);
                if (cJSON_IsNumber(a) && (a->valueint == 0 || a->valueint == 1)) {
                    t.aff[k] = a->valueint != 0;
                } else {
                    st->invalid++;  // 非 0/1 一律當 0（唔准跑嗰核）
                }
            }
            // [1,1] 係不合法輸入（一個租戶任務只可以跑一核）：整條 affinity 當無效，
            // 寫返 (0,0)（最安全：唔跑）＋invalid++；唔好靜靜幫佢揀一核。
            if (t.aff[0] && t.aff[1]) {
                st->invalid++;
                t.aff[0] = false;
                t.aff[1] = false;
            }
        }

        out->tasks[out->n_tasks++] = t;
    }
    return ESP_OK;
}

// ───────────────────────── resources ─────────────────────────

esp_err_t nc_cfg_apply_resources(const cJSON *root, nc_resources_cfg_t *out, nc_cfg_stat_t *st)
{
    if (out == NULL || st == NULL) {
        return ESP_ERR_INVALID_ARG;
    }
    *out = *nc_cfg_defaults_resources();
    memset(st, 0, sizeof(*st));

    if (root == NULL) {
        st->missing = 1;
        return ESP_OK;
    }
    if (!cJSON_IsObject(root)) {
        st->bad_json = 1;
        *out = *nc_cfg_defaults_resources();
        return ESP_OK;
    }

    const cJSON *ver = item(root, "version");
    if (ver == NULL) {
        st->defaulted++;
    } else if (!cJSON_IsNumber(ver) || ver->valueint != NC_CFG_SCHEMA_VERSION) {
        st->bad_version = 1;
        return ESP_OK;
    }

    static const char *const root_keys[] = { "version", "_comment", "resources" };
    note_unknown(root, root_keys, sizeof(root_keys) / sizeof(root_keys[0]), st);

    const cJSON *arr = item(root, "resources");
    if (arr == NULL) {
        st->defaulted++;
        return ESP_OK;
    }
    if (!cJSON_IsArray(arr)) {
        st->invalid++;
        return ESP_OK;
    }

    out->n_res = 0;
    const cJSON *it = NULL;
    cJSON_ArrayForEach(it, arr) {
        if (out->n_res >= NC_CFG_MAX_RES) {
            st->invalid++;
            break;
        }
        nc_res_cfg_t r;
        memset(&r, 0, sizeof(r));

        const cJSON *nm = item(it, "name");
        if (!cJSON_IsString(nm) || nm->valuestring == NULL || nm->valuestring[0] == '\0' ||
            strlen(nm->valuestring) >= NC_CFG_RES_NAME_MAX) {
            st->invalid++;
            continue;
        }
        snprintf(r.name, sizeof(r.name), "%s", nm->valuestring);

        const cJSON *ty = item(it, "type");
        if (!cJSON_IsString(ty) || ty->valuestring == NULL) {
            st->invalid++;
            continue;
        }
        if (strcmp(ty->valuestring, "buf") == 0) {
            r.type = 0;
        } else if (strcmp(ty->valuestring, "cmd") == 0) {
            r.type = 1;
        } else if (strcmp(ty->valuestring, "hw") == 0) {
            r.type = 2;
        } else if (strcmp(ty->valuestring, "provide") == 0) {
            r.type = 3;
        } else if (strcmp(ty->valuestring, "module") == 0) {
            r.type = 4;
        } else {
            st->invalid++;
            continue;
        }

        const cJSON *pr = item(it, "provider");
        if (cJSON_IsString(pr) && pr->valuestring != NULL) {
            snprintf(r.provider, sizeof(r.provider), "%s", pr->valuestring);
        } else {
            st->defaulted++;
        }

        const cJSON *by = item(it, "bytes");
        if (cJSON_IsNumber(by) && by->valueint >= 0) {
            r.bytes = (uint32_t)by->valueint;
        } else if (by != NULL) {
            st->invalid++;
        }

        const cJSON *ex = item(it, "exclusive");
        if (cJSON_IsBool(ex)) {
            r.exclusive = cJSON_IsTrue(ex);
        } else if (ex != NULL) {
            st->invalid++;
        }

        out->res[out->n_res++] = r;
    }
    return ESP_OK;
}

// ───────────────────────── 應用硬件（device）層 ─────────────────────────
// `devices.json` = driver.json 的 runtime 鏡像。**只有 LED 已實作**；其餘 device
// （TFT／PCA9685／SD…）仍然冇 driver，所以 enable=1 會記錄＋大聲 warn（唔靜默）。
static bool get_u32_opt(const cJSON *o, const char *key, uint32_t *out,
                        uint32_t lo, uint32_t hi, nc_cfg_stat_t *st)
{
    const cJSON *v = item(o, key);
    if (v == NULL) {
        return false;
    }
    if (!cJSON_IsNumber(v) || v->valuedouble < (double)lo || v->valuedouble > (double)hi) {
        st->invalid++;
        return false;
    }
    *out = (uint32_t)v->valuedouble;
    return true;
}

// driver.json 的 enable 寫 1／0（數字），手寫 JSON 又可能寫 true／false；
// 兩種都要收（cJSON_IsTrue 只認 true，唔收 1 —— 曾經因此令種子檔一落地就被當成關）。
static bool dev_enabled(const cJSON *o)
{
    const cJSON *v = item(o, "enable");
    if (cJSON_IsBool(v)) {
        return cJSON_IsTrue(v);
    }
    if (cJSON_IsNumber(v)) {
        return v->valueint != 0;
    }
    return false;
}

static uint8_t led_backend_of(const char *s)
{
    if (s == NULL) {
        return NC_LED_BACKEND_NONE;
    }
    if (strcmp(s, "i80") == 0)     return NC_LED_BACKEND_I80;
    if (strcmp(s, "spi") == 0)     return NC_LED_BACKEND_SPI;
    if (strcmp(s, "rmt") == 0)     return NC_LED_BACKEND_RMT;
    if (strcmp(s, "parlio") == 0)  return NC_LED_BACKEND_PARLIO;
    if (strcmp(s, "direct") == 0)  return NC_LED_BACKEND_DIRECT;
    if (strcmp(s, "mock") == 0)    return NC_LED_BACKEND_MOCK;
    return NC_LED_BACKEND_NONE;
}

static bool led_fmt_known(const char *s)
{
    static const char *k[] = { "ws2812", "ws2812w", "ws2815", "ws2801", "apa102" };
    for (size_t i = 0; i < sizeof(k) / sizeof(k[0]); i++) {
        if (strcmp(s, k[i]) == 0) {
            return true;
        }
    }
    return false;
}

static void apply_dev_led(const cJSON *o, nc_devices_cfg_t *out, nc_cfg_stat_t *st)
{
    nc_led_cfg_t *l = &out->led;
    memset(l, 0, sizeof(*l));
    l->present = true;
    l->enable = dev_enabled(o);
    l->bus = -1;

    const cJSON *bk = item(o, "backend");
    const uint8_t backend = led_backend_of(cJSON_IsString(bk) ? bk->valuestring : NULL);
    if (bk == NULL) {
        st->defaulted++;
    } else if (backend == NC_LED_BACKEND_NONE) {
        st->invalid++;
        ESP_LOGW(TAG, "devices.json LED.backend 看不懂 → 這組停用");
        l->enable = false;
    }
    l->backend = backend;

    const cJSON *bus = item(o, "bus");
    if (cJSON_IsObject(bus)) {
        const cJSON *ix = item(bus, "index");
        if (cJSON_IsNumber(ix) && ix->valueint >= -1 && ix->valueint <= 1) {
            l->bus = (int8_t)ix->valueint;
        } else {
            st->invalid++;
        }
        const cJSON *ty = item(bus, "type");
        const char *want = (backend == NC_LED_BACKEND_I80) ? "i80"
                         : (backend == NC_LED_BACKEND_SPI) ? "spi" : NULL;
        if (want != NULL &&
            !(cJSON_IsString(ty) && strcmp(ty->valuestring, want) == 0)) {
            st->invalid++;
            ESP_LOGW(TAG, "devices.json LED.bus.type 要係 \"%s\"（backend 一致）→ 這組停用", want);
            l->enable = false;
        }
    } else if (bus != NULL) {
        st->invalid++;
    }

    const cJSON *lanes = item(o, "lanes");
    if (cJSON_IsNumber(lanes)) {
        const int v = lanes->valueint;
        if (v >= 1 && v <= 16) {
            l->lanes = (uint8_t)v;
        } else {
            st->invalid++;
            l->lanes = 1;
        }
    } else {
        l->lanes = 1;
        st->defaulted++;
    }

    const cJSON *px = item(o, "px");
    if (cJSON_IsNumber(px) && px->valueint >= 1 && px->valueint <= 65535) {
        l->px = (uint16_t)px->valueint;
    } else {
        st->invalid++;
    }

    const cJSON *fmt = item(o, "format");
    const char *fs = cJSON_IsString(fmt) ? fmt->valuestring : "";
    if (fs[0] == '\0' || strlen(fs) >= NC_CFG_LED_FMT_MAX || !led_fmt_known(fs)) {
        st->invalid++;
        snprintf(l->fmt, sizeof(l->fmt), "ws2812");
    } else {
        snprintf(l->fmt, sizeof(l->fmt), "%s", fs);
    }

    const cJSON *tim = item(o, "timing");
    if (cJSON_IsObject(tim)) {
        uint32_t v = 0;
        if (get_u32_opt(tim, "pclk_hz", &v, 100000, 80000000, st)) {
            l->clk_hz = v;
        } else if (get_u32_opt(tim, "clk_hz", &v, 100000, 80000000, st)) {
            l->clk_hz = v;
        }
        if (get_u32_opt(tim, "bit_cells", &v, 0, 8, st)) {
            l->bit_cells = (uint8_t)v;
        }
        if (get_u32_opt(tim, "t0h", &v, 0, 8, st)) {
            l->t0h = (uint8_t)v;
        }
        if (get_u32_opt(tim, "t1h", &v, 0, 8, st)) {
            l->t1h = (uint8_t)v;
        }
    }
}

// driver.json 的 TFT 段 → device 參數（冇腳位；腳位在 hardware.json 的 TFT 段）。

// 顯示管線 stage 名 → kind（driver.json:TFT.pipeline.stages[].stage）。
typedef struct {
    const char *name;
    uint8_t     kind;
} disp_stage_name_t;

static const disp_stage_name_t k_disp_stage_names[] = {
    { "fmt",        NC_DISP_STAGE_FMT },
    { "brightness", NC_DISP_STAGE_BRIGHTNESS },
    { "gamma",      NC_DISP_STAGE_GAMMA },
    { "contrast",   NC_DISP_STAGE_CONTRAST },
    { "gain",       NC_DISP_STAGE_GAIN },
    { "posterize",  NC_DISP_STAGE_POSTERIZE },
    { "invert",     NC_DISP_STAGE_INVERT },
    { "fill",       NC_DISP_STAGE_FILL },
    { "border",     NC_DISP_STAGE_BORDER },
    { "checksum",   NC_DISP_STAGE_CHECKSUM },
};

static int disp_stage_kind(const char *name)
{
    for (size_t i = 0; i < sizeof(k_disp_stage_names) / sizeof(k_disp_stage_names[0]); i++) {
        if (strcmp(k_disp_stage_names[i].name, name) == 0) {
            return k_disp_stage_names[i].kind;
        }
    }
    return -1;
}

// driver.json:TFT.pipeline：
//   { "slots":3, "tile_lines":20, "stages":[{"stage":"fmt"},{"stage":"brightness","percent":80}] }
// 缺段 = 預設（fmt＋brightness 100%）。stage 種類／參數範圍喺呢度擋，lvgl_task 只負責建 LUT。
static void apply_dev_tft_pipeline(const cJSON *o, nc_tft_dev_cfg_t *t, nc_cfg_stat_t *st)
{
    nc_cfg_disp_pipeline_t *p = &t->pipeline;
    memset(p, 0, sizeof(*p));
    const cJSON *pl = item(o, "pipeline");
    if (pl == NULL) {
        return;
    }
    if (!cJSON_IsObject(pl)) {
        st->invalid++;
        return;
    }
    p->present = true;
    p->slots = (uint8_t)get_int(pl, "slots", 0, 0, 6, st);
    p->tile_lines = (uint8_t)get_int(pl, "tile_lines", 0, 0, 24, st);

    const cJSON *stages = item(pl, "stages");
    if (!cJSON_IsArray(stages)) {
        st->invalid++;
        p->errors++;
        return;
    }
    const cJSON *it = NULL;
    cJSON_ArrayForEach(it, stages) {
        if (p->n_stages >= NC_CFG_DISP_STAGES_MAX) {
            st->invalid++;
            p->errors++;
            break;
        }
        const char *name = NULL;
        if (cJSON_IsObject(it)) {
            const cJSON *nm = item(it, "stage");
            if (cJSON_IsString(nm)) {
                name = nm->valuestring;
            }
        }
        const int kind = (name != NULL) ? disp_stage_kind(name) : -1;
        if (kind < 0) {
            ESP_LOGW(TAG, "driver.json TFT.pipeline：未知 stage %s", name ? name : "(缺)");
            st->invalid++;
            p->errors++;
            continue;
        }
        nc_cfg_disp_stage_t *dst = &p->stages[p->n_stages];
        dst->kind = (uint8_t)kind;
        switch (kind) {
        case NC_DISP_STAGE_BRIGHTNESS:
            dst->a = (uint8_t)get_int(it, "percent", 100, 0, 100, st);
            break;
        case NC_DISP_STAGE_GAMMA:
            dst->a = (uint8_t)get_int(it, "gamma", 220, 20, 300, st);
            dst->b = (uint8_t)get_int(it, "brightness", 100, 0, 100, st);
            break;
        case NC_DISP_STAGE_CONTRAST:
            dst->a = (uint8_t)get_int(it, "percent", 100, 0, 200, st);
            break;
        case NC_DISP_STAGE_GAIN:
            dst->a = (uint8_t)get_int(it, "r", 100, 0, 200, st);
            dst->b = (uint8_t)get_int(it, "g", 100, 0, 200, st);
            dst->c = (uint8_t)get_int(it, "b", 100, 0, 200, st);
            break;
        case NC_DISP_STAGE_POSTERIZE:
            dst->a = (uint8_t)get_int(it, "step", 1, 1, 31, st);
            break;
        case NC_DISP_STAGE_FILL:
        case NC_DISP_STAGE_BORDER:
            dst->color = (uint16_t)get_int(it, "color", 0, 0, 65535, st);
            if (kind == NC_DISP_STAGE_BORDER) {
                dst->a = (uint8_t)get_int(it, "width", 1, 1, 8, st);
            }
            break;
        default:
            break;   // fmt／invert／checksum 冇參數
        }
        p->n_stages++;
    }
    if (t->enable) {
        ESP_LOGI(TAG, "driver.json TFT.pipeline：%u stage（slots %u、tile %u 行）%s",
                 (unsigned)p->n_stages, (unsigned)p->slots, (unsigned)p->tile_lines,
                 p->errors ? "（有解析錯誤）" : "");
    }
}

static void apply_dev_tft(const cJSON *o, nc_devices_cfg_t *out, nc_cfg_stat_t *st)
{
    nc_tft_dev_cfg_t *t = &out->tft;
    memset(t, 0, sizeof(*t));
    t->present = true;
    t->enable = dev_enabled(o);

    get_str(o, "profile", t->profile, sizeof(t->profile), "ST7789", st);
    t->width = (uint16_t)get_int(o, "width", 240, 16, 1024, st);
    t->height = (uint16_t)get_int(o, "height", 320, 16, 1024, st);
    const int rot = get_int(o, "rotation", 0, 0, 270, st);
    if (rot != 0 && rot != 90 && rot != 180 && rot != 270) {
        st->invalid++;
        t->rotation = 0;
    } else {
        t->rotation = (uint8_t)rot;
    }
    const cJSON *co = item(o, "color_order");
    if (co != NULL && cJSON_IsString(co) && strcmp(co->valuestring, "BGR") == 0) {
        t->color_order = 1;
    } else if (co != NULL && cJSON_IsString(co) &&
               strcmp(co->valuestring, "RGB") != 0) {
        st->invalid++;
    }
    t->invert = get_bool(o, "invert", false, st) ? 1 : 0;
    t->init_variant = (uint8_t)get_int(o, "init_variant", 0, 0, 3, st);
    t->brightness = (uint8_t)get_int(o, "brightness", 100, 0, 100, st);
    apply_dev_tft_pipeline(o, t, st);
    if (t->enable) {
        ESP_LOGI(TAG, "driver.json TFT：%s %ux%u rotation %u %s%s variant %u brightness %u%%",
                 t->profile, (unsigned)t->width, (unsigned)t->height,
                 (unsigned)t->rotation, t->color_order ? "BGR" : "RGB",
                 t->invert ? " inverted" : "", (unsigned)t->init_variant,
                 (unsigned)t->brightness);
    }
}

// 已知但未有 driver 的 device（enable=1 要 warn，唔好靜默）。
static const char *const k_unimpl[] = {
    "APA102", "PCA9685", "Audio", "PCM5102",
    "GT1151Q", "HUSB238", "uartMotor", "XL9555", "SDcard",
};

static bool is_known_device(const char *k)
{
    static const char *const k_known[] = {
        "LED", "WS2812", "led", "version", "_comment", "SD",
        "LED_PWM", "LED_WS2812", "LED_PCA9685", "LED_APA102", "TFT",
    };
    for (size_t i = 0; i < sizeof(k_known) / sizeof(k_known[0]); i++) {
        if (strcmp(k, k_known[i]) == 0) {
            return true;
        }
    }
    for (size_t i = 0; i < sizeof(k_unimpl) / sizeof(k_unimpl[0]); i++) {
        if (strcmp(k, k_unimpl[i]) == 0) {
            return true;
        }
    }
    return false;
}


// ── 2026-11-28：LED_WS2812 系列（每 list item = 一條線）────────────────
// 新設定形狀：
//   "LED_WS2812": { "enable":1, "list":[
//       { "bus": {"type":"i80","index":0}, "px":256, "order":"GRB", "d_stay":0 }, ... ] }
// 暫時仍然填 legacy nc_led_cfg_t（render 重用現有 I80 後端）：
//   bus = 0（S3 只有一個 I80）、lanes = list 數、px = 每條線 px、fmt 由 order 決定；
//   timing 唔讀（codec 用預設）。
static bool led_order_has_w(const char *s)
{
    if (s == NULL) {
        return false;
    }
    for (const char *p = s; *p != '\0'; p++) {
        if (*p == 'W' || *p == 'w') {
            return true;
        }
    }
    return false;
}

static void apply_led_ws2812(const cJSON *o, nc_devices_cfg_t *out, nc_cfg_stat_t *st)
{
    nc_led_cfg_t *l = &out->led;
    memset(l, 0, sizeof(*l));
    l->present = true;
    l->enable = dev_enabled(o);
    l->backend = NC_LED_BACKEND_I80;
    l->bus = 0;
    snprintf(l->fmt, sizeof(l->fmt), "ws2812");

    const cJSON *list = item(o, "list");
    if (!cJSON_IsArray(list)) {
        st->invalid++;
        ESP_LOGW(TAG, "driver.json LED_WS2812：enable=1 但 list 唔係陣列 → 這組停用");
        l->enable = false;
        return;
    }
    const uint16_t n = (uint16_t)cJSON_GetArraySize(list);
    if (n > 16) {
        st->invalid++;
        ESP_LOGW(TAG, "driver.json LED_WS2812：%u 條線（I80 上限 16）→ 只讀前 16 條",
                 (unsigned)n);
        l->enable = false;
        return;
    }
    if (l->enable && n == 0) {
        st->invalid++;
        ESP_LOGW(TAG, "driver.json LED_WS2812：enable=1 但 list 係空 → 這組停用");
        l->enable = false;
        return;
    }

    // 2026-12-03：bus.type 決定 backend。
    //   i80：item i = data line i；lanes = 條數。
    //   rmt：一條 channel ＝ 一條線；legacy cfg 只有一個 backend／bus，
    //        所以 list 只可以 1 項（多線 RMT 要等 render 支援多後端）。
    bool rmt = false;
    uint16_t px0 = 0;
    const cJSON *it = NULL;
    uint16_t i = 0;
    bool fmt_w = false;
    cJSON_ArrayForEach(it, list) {
        if (!cJSON_IsObject(it)) {
            st->invalid++;
            continue;
        }
        const cJSON *bus = item(it, "bus");
        const cJSON *ty = cJSON_IsObject(bus) ? item(bus, "type") : NULL;
        const char *ts = cJSON_IsString(ty) ? ty->valuestring : NULL;
        if (i == 0) {
            if (ts != NULL && strcmp(ts, "i80") == 0) {
                rmt = false;
            } else if (ts != NULL && strcmp(ts, "rmt") == 0) {
                rmt = true;
            } else {
                st->invalid++;
                ESP_LOGW(TAG, "LED_WS2812.list[0].bus.type 要係 \"i80\" 或 \"rmt\" → 這組停用");
                l->enable = false;
            }
        }
        if (rmt) {
            if (ts == NULL || strcmp(ts, "rmt") != 0 || n != 1) {
                st->invalid++;
                ESP_LOGW(TAG, "LED_WS2812（rmt）：一條 channel 一條線，list 只可以 1 項"
                              "（一份 config 一個 backend）→ 這組停用");
                l->enable = false;
            }
            const cJSON *ix = cJSON_IsObject(bus) ? item(bus, "index") : NULL;
            if (!cJSON_IsNumber(ix) || ix->valueint < 0 || ix->valueint > 7) {
                st->invalid++;
                ESP_LOGW(TAG, "LED_WS2812.list[%u].bus.index 要係 RMT 通道 index（0..7）",
                         (unsigned)i);
                l->enable = false;
            } else {
                l->backend = NC_LED_BACKEND_RMT;
                l->bus = (int8_t)ix->valueint;
            }
        } else {
            const cJSON *ix = cJSON_IsObject(bus) ? item(bus, "index") : NULL;
            if (!cJSON_IsNumber(ix) || ix->valueint != (int)i) {
                st->invalid++;
                ESP_LOGW(TAG, "LED_WS2812.list[%u].bus.index 要係 %u（第幾條 data line）",
                         (unsigned)i, (unsigned)i);
                l->enable = false;
            }
        }
        const cJSON *px = item(it, "px");
        if (!cJSON_IsNumber(px) || px->valueint < 1 || px->valueint > 65535) {
            st->invalid++;
            l->enable = false;
        } else {
            const uint16_t p = (uint16_t)px->valueint;
            if (i < 16) {
                l->line_px[i] = p;
            }
            if (p > px0) {
                px0 = p;      // legacy px = max；真實每線 px 喺 line_px[]
            }
        }
        const cJSON *order = item(it, "order");
        if (cJSON_IsString(order) && led_order_has_w(order->valuestring)) {
            fmt_w = true;
        }
        i++;
    }
    if (l->enable) {
        if (rmt) {
            l->lanes = 1;
            l->px = px0;
            l->n_line = 0;          // 單線：px 就是整條
        } else {
            l->lanes = (uint8_t)i;
            l->px = px0;            // legacy：max(px)；line_px[] 才是每線獨立 px
            l->n_line = (uint8_t)i;
        }
        if (fmt_w) {
            snprintf(l->fmt, sizeof(l->fmt), "ws2812w");
        }
        ESP_LOGI(TAG, "driver.json LED_WS2812：%s %u 條線 × %u px、fmt=%s（timing 由 driver 內建）",
                 rmt ? "rmt" : "i80", (unsigned)l->lanes, (unsigned)l->px, l->fmt);
    }
}

// ── LED_PCA9685（2026-12-22）：逐塊獨立 address（唔用 ALLCALL）──────────────
// { "enable":1, "list":[ { "bus":{"type":"i2c","index":0},
//   "address":["0x40","0x41"], "px":16, "d_stay":2048 }, ... ] }
// 每個 address = 一塊 PCA；list item 可以一次列多塊（共用 px／d_stay／bus）。
// canonical frame 長度 = Σ px；backend 用 W byte → duty=(w<<4)|(w>>4)。
static bool pca_addr_parse(const cJSON *v, uint8_t *out)
{
    int a = -1;
    if (cJSON_IsString(v) && v->valuestring != NULL) {
        char *end = NULL;
        long n = strtol(v->valuestring, &end, 0);
        if (end != NULL && *end == '\0' && n >= 0 && n <= 255) {
            a = (int)n;
        }
    } else if (cJSON_IsNumber(v)) {
        a = v->valueint;
    }
    if (a < 0x08 || a > 0x77 || a == 0x70) {   // 0x70=ALLCALL；唔用廣播
        return false;
    }
    *out = (uint8_t)a;
    return true;
}

static void apply_led_pca9685(const cJSON *o, nc_devices_cfg_t *out, nc_cfg_stat_t *st)
{
    nc_led_cfg_t *l = &out->led;
    memset(l, 0, sizeof(*l));
    l->present = true;
    l->enable = dev_enabled(o);
    l->backend = NC_LED_BACKEND_PCA9685;
    l->lanes = 1;
    l->bus = -1;
    snprintf(l->fmt, sizeof(l->fmt), "ws2812w");
    if (!l->enable) {
        return;
    }
    const cJSON *list = item(o, "list");
    if (!cJSON_IsArray(list)) {
        st->invalid++;
        ESP_LOGW(TAG, "driver.json LED_PCA9685：enable=1 但 list 唔係陣列 → 停用");
        l->enable = false;
        return;
    }
    const cJSON *it = NULL;
    int item_i = 0;
    uint32_t total = 0;
    cJSON_ArrayForEach(it, list) {
        if (!cJSON_IsObject(it)) {
            st->invalid++;
            item_i++;
            continue;
        }
        const cJSON *bus = item(it, "bus");
        const cJSON *ty = cJSON_IsObject(bus) ? item(bus, "type") : NULL;
        const cJSON *ix = cJSON_IsObject(bus) ? item(bus, "index") : NULL;
        if (!cJSON_IsString(ty) || strcmp(ty->valuestring, "i2c") != 0 ||
            !cJSON_IsNumber(ix) || ix->valueint < 0 || ix->valueint >= NC_CFG_MAX_I2C) {
            st->invalid++;
            ESP_LOGW(TAG, "LED_PCA9685.list[%d].bus 要係 {type:\"i2c\",index:0..%d} → 停用",
                     item_i, NC_CFG_MAX_I2C - 1);
            l->enable = false;
            item_i++;
            continue;
        }
        const uint8_t bus_i = (uint8_t)ix->valueint;
        int px = get_int(it, "px", 16, 1, 16, st);
        int ds = get_int(it, "d_stay", 0, 0, 4095, st);
        if (item(it, "d_stay") == NULL) {
            ds = get_int(it, "dStay", ds, 0, 4095, st);
        }
        const cJSON *addrs = item(it, "address");
        if (!cJSON_IsArray(addrs) || cJSON_GetArraySize(addrs) == 0) {
            st->invalid++;
            ESP_LOGW(TAG, "LED_PCA9685.list[%d].address 要係非空陣列（逐塊 address）", item_i);
            l->enable = false;
            item_i++;
            continue;
        }
        const cJSON *av = NULL;
        cJSON_ArrayForEach(av, addrs) {
            uint8_t a = 0;
            if (!pca_addr_parse(av, &a)) {
                st->invalid++;
                ESP_LOGW(TAG, "LED_PCA9685.list[%d].address 唔合法（0x08..0x77，唔用 0x70）", item_i);
                l->enable = false;
                continue;
            }
            if (l->pca_n >= 16) {
                st->invalid++;
                l->enable = false;
                continue;
            }
            const uint8_t k = l->pca_n++;
            l->pca_bus[k] = bus_i;
            l->pca_addr[k] = a;
            l->pca_px[k] = (uint8_t)px;
            l->pca_dstay[k] = (uint16_t)ds;
            total += (uint32_t)px;
            if (l->bus < 0) {
                l->bus = (int8_t)bus_i;
            }
        }
        item_i++;
    }
    if (l->enable && l->pca_n == 0) {
        st->invalid++;
        l->enable = false;
        ESP_LOGW(TAG, "LED_PCA9685.enable=1 但冇有效 address → 停用");
        return;
    }
    l->px = (uint16_t)((total > 65535u) ? 65535u : total);
    if (l->enable) {
        ESP_LOGI(TAG, "driver.json LED_PCA9685：%u 塊 × 16ch，frame=%u px（pca backend）",
                 (unsigned)l->pca_n, (unsigned)l->px);
    }
}

static void apply_devices(const cJSON *root, nc_devices_cfg_t *out, nc_cfg_stat_t *st)
{
    memset(out, 0, sizeof(*out));
    if (!cJSON_IsObject(root)) {
        return;
    }
    out->present = true;

    // 新系列：LED_PCA9685（獨立 address）優先；其次 LED_WS2812；最後 legacy LED。
    const cJSON *pca = item(root, "LED_PCA9685");
    const cJSON *ws = item(root, "LED_WS2812");
    if (cJSON_IsObject(pca)) {
        out->led_decl = true;
        apply_led_pca9685(pca, out, st);
        if (cJSON_IsObject(ws)) {
            ESP_LOGW(TAG, "driver.json 同時有 LED_PCA9685 同 LED_WS2812 → 以 LED_PCA9685 為準");
        }
    } else if (cJSON_IsObject(ws)) {
        out->led_decl = true;
        apply_led_ws2812(ws, out, st);
    } else {
        const cJSON *led = item(root, "LED");
        if (led == NULL) {
            led = item(root, "WS2812");
        }
        if (led == NULL) {
            led = item(root, "led");
        }
        if (cJSON_IsObject(led)) {
            out->led_decl = true;
            apply_dev_led(led, out, st);
        }
    }

    const cJSON *tft = item(root, "TFT");
    if (cJSON_IsObject(tft)) {
        apply_dev_tft(tft, out, st);
    }

    for (size_t i = 0; i < sizeof(k_unimpl) / sizeof(k_unimpl[0]); i++) {
        const cJSON *d = item(root, k_unimpl[i]);
        if (!cJSON_IsObject(d)) {
            continue;
        }
        if (dev_enabled(d) && out->n_unimpl < NC_CFG_MAX_UNIMPL) {
            snprintf(out->unimpl[out->n_unimpl].name,
                     sizeof(out->unimpl[0].name), "%s", k_unimpl[i]);
            out->unimpl[out->n_unimpl].enable = true;
            out->n_unimpl++;
        }
    }

    const cJSON *it = NULL;
    cJSON_ArrayForEach(it, root) {
        if (it->string != NULL && !is_known_device(it->string)) {
            st->unknown++;
        }
    }
}

// 純解析（host test 用；同 nc_cfg_apply_hardware 對稱）。
esp_err_t nc_cfg_apply_devices(const cJSON *root, nc_devices_cfg_t *out, nc_cfg_stat_t *st)
{
    if (out == NULL || st == NULL) {
        return ESP_ERR_INVALID_ARG;
    }
    memset(st, 0, sizeof(*st));
    apply_devices(root, out, st);
    return ESP_OK;
}

// ───────────────────────── 存取 ─────────────────────────

esp_err_t nc_cfg_boot(void)
{
    cfg_ops_ensure();
    nc_cfg_raw_hash_begin();
#if defined(ESP_PLATFORM)
    const esp_err_t e = cfg_boot_cached();
#else
    const esp_err_t e = nc_cfg_boot_ex(NULL, 0);
#endif
    nc_cfg_raw_hash_end();
    return e;
}

// ── 統一狀態管理器：config 查詢入口全部經 cache_tbl lookup ops（owner=boot）──
// 內部 build/parse 仍然用 static structs；public getters 唔再直接摸 array。
enum {
    CFG_K_SYSTEM = 0,
    CFG_K_TASKS,
    CFG_K_HARDWARE,
    CFG_K_DEVICES,
    CFG_K_RESOURCES,
    CFG_K_LINK,
    CFG_K_ROUTE,
};

static const nc_link_cfg_t *cfg_link_internal(const char *name);
static const nc_route_cfg_t *cfg_route_internal(const char *name);

static const void *cfg_ops_find(uint32_t kind, const char *q, void *ctx)
{
    (void)ctx;
    switch (kind) {
    case CFG_K_SYSTEM:    return &s_sys;
    case CFG_K_TASKS:     return &s_tasks;
    case CFG_K_HARDWARE:  return &s_hw;
    case CFG_K_DEVICES:   return &s_dev;
    case CFG_K_RESOURCES: return &s_resources;
    case CFG_K_LINK:      return (q != NULL) ? cfg_link_internal(q) : NULL;
    case CFG_K_ROUTE:     return (q != NULL) ? cfg_route_internal(q) : NULL;
    default: return NULL;
    }
}
static const void *cfg_ops_at(uint32_t kind, uint32_t i, void *ctx) { (void)kind; (void)i; (void)ctx; return NULL; }
static uint32_t cfg_ops_count(uint32_t kind, void *ctx) { (void)kind; (void)ctx; return 0u; }

static nc_cache_tbl_lookup_t s_cfg_ops;
static bool s_cfg_ops_ok;
static bool s_cfg_ops_tried;

static void cfg_ops_ensure(void)
{
    if (s_cfg_ops_tried) {
        return;
    }
    s_cfg_ops_tried = true;
    s_cfg_ops.find = cfg_ops_find;
    s_cfg_ops.at = cfg_ops_at;
    s_cfg_ops.count = cfg_ops_count;
    s_cfg_ops.ctx = NULL;
    s_cfg_ops_ok = nc_cache_tbl_set_lookup(NC_CACHE_TBL_CFG,
                                           NC_CACHE_TBL_OWNER_BOOT, &s_cfg_ops);
}

const nc_system_cfg_t *nc_cfg_system(void)
{
    cfg_ops_ensure();
    if (s_cfg_ops_ok) {
        const void *p = nc_cache_tbl_find(NC_CACHE_TBL_CFG, CFG_K_SYSTEM, "");
        if (p != NULL) {
            return (const nc_system_cfg_t *)p;
        }
    }
    return &s_sys;
}

// 開機階段專用（state 套 override）；執行期唔好經呢個改。
nc_system_cfg_t *nc_cfg_system_mut(void)
{
    return &s_sys;
}

nc_hardware_cfg_t *nc_cfg_hardware_mut(void)
{
    return &s_hw;
}

nc_devices_cfg_t *nc_cfg_devices_mut(void)
{
    return &s_dev;
}

const nc_tasks_cfg_t *nc_cfg_tasks(void)
{
    cfg_ops_ensure();
    if (s_cfg_ops_ok) {
        const void *p = nc_cache_tbl_find(NC_CACHE_TBL_CFG, CFG_K_TASKS, "");
        if (p != NULL) return (const nc_tasks_cfg_t *)p;
    }
    return &s_tasks;
}

const nc_resources_cfg_t *nc_cfg_resources(void)
{
    cfg_ops_ensure();
    if (s_cfg_ops_ok) {
        const void *p = nc_cache_tbl_find(NC_CACHE_TBL_CFG, CFG_K_RESOURCES, "");
        if (p != NULL) return (const nc_resources_cfg_t *)p;
    }
    return &s_resources;
}

const nc_hardware_cfg_t *nc_cfg_hardware(void)
{
    cfg_ops_ensure();
    if (s_cfg_ops_ok) {
        const void *p = nc_cache_tbl_find(NC_CACHE_TBL_CFG, CFG_K_HARDWARE, "");
        if (p != NULL) return (const nc_hardware_cfg_t *)p;
    }
    return &s_hw;
}

const nc_devices_cfg_t *nc_cfg_devices(void)
{
    cfg_ops_ensure();
    if (s_cfg_ops_ok) {
        const void *p = nc_cache_tbl_find(NC_CACHE_TBL_CFG, CFG_K_DEVICES, "");
        if (p != NULL) return (const nc_devices_cfg_t *)p;
    }
    return &s_dev;
}

const nc_cfg_stat_t *nc_cfg_stat_of(const char *layer)
{
    if (layer == NULL) {
        return NULL;
    }
    if (strcmp(layer, "system") == 0) {
        return &s_sys_stat;
    }
    if (strcmp(layer, "tasks") == 0) {
        return &s_tasks_stat;
    }
    if (strcmp(layer, "resources") == 0) {
        return &s_resources_stat;
    }
    if (strcmp(layer, "hardware") == 0) {
        return &s_hw_stat;
    }
    if (strcmp(layer, "driver") == 0 || strcmp(layer, "devices") == 0) {
        return &s_dev_stat;
    }
    return NULL;
}

static const nc_link_cfg_t *cfg_link_internal(const char *name)
{
    if (name == NULL) {
        return NULL;
    }
    for (uint8_t i = 0; i < s_sys.n_links; i++) {
        if (strcmp(s_sys.links[i].name, name) == 0) {
            return &s_sys.links[i];
        }
    }
    return NULL;
}

static const nc_route_cfg_t *cfg_route_internal(const char *name)
{
    if (name == NULL) {
        return NULL;
    }
    for (uint8_t i = 0; i < s_sys.n_routes; i++) {
        if (strcmp(s_sys.routes[i].in, name) == 0) {
            return &s_sys.routes[i];
        }
    }
    return NULL;
}

const nc_link_cfg_t *nc_cfg_link(const char *name)
{
    if (name == NULL) {
        return NULL;
    }
    cfg_ops_ensure();
    if (s_cfg_ops_ok) {
        return (const nc_link_cfg_t *)nc_cache_tbl_find(NC_CACHE_TBL_CFG, CFG_K_LINK, name);
    }
    return cfg_link_internal(name);
}

const nc_route_cfg_t *nc_cfg_route(const char *name)
{
    if (name == NULL) {
        return NULL;
    }
    cfg_ops_ensure();
    if (s_cfg_ops_ok) {
        return (const nc_route_cfg_t *)nc_cache_tbl_find(NC_CACHE_TBL_CFG, CFG_K_ROUTE, name);
    }
    return cfg_route_internal(name);
}

bool nc_cfg_layer_bad(const char *layer)
{
    const nc_cfg_stat_t *st = nc_cfg_stat_of(layer);
    if (st == NULL) {
        return true;
    }
    return st->missing != 0 || st->bad_json != 0 || st->bad_version != 0;
}

// ───────────────────────── 核數收斂（單核板） ─────────────────────────
//
// 「decode0」／「decode1」是固定字串：decode10 唔可以當成 decode1（長度要一齊比）。
static bool is_decode(const char *s, int core)
{
    return s != NULL && strncmp(s, "decode", 6) == 0 &&
           s[6] == (char)('0' + core) && s[7] == '\0';
}

nc_cfg_merge_t nc_cfg_merge_cores_in(nc_system_cfg_t *sys, nc_tasks_cfg_t *tasks,
                                     int cores)
{
    nc_cfg_merge_t m = { .routes = 0, .tasks = 0 };
    if (cores >= 2) {
        return m;          // 雙核：config 寫咩就係咩，一個 byte 都唔改
    }

    // ① routes：decode1 → decode0。字串同長度，原位改寫（name 上限 16，夠位）。
    if (sys != NULL) {
        for (uint8_t i = 0; i < sys->n_routes && i < NC_CFG_MAX_ROUTES; i++) {
            nc_route_cfg_t *r = &sys->routes[i];
            for (uint8_t k = 0; k < r->n_out && k < NC_CFG_MAX_OUT; k++) {
                if (!is_decode(r->out[k], 1)) {
                    continue;
                }
                memcpy(r->out[k], "decode0", sizeof("decode0"));
                m.routes++;
            }
        }
    }

    // ② tasks：affinity 由 core1 搬到 core0。非法 (1,1) 亦只留 core0。
    //    未寫過的 (0,0)（= 唔跑）保持原樣 —— 合併唔等於「幫你開任務」。
    if (tasks != NULL) {
        for (uint8_t i = 0; i < tasks->n_tasks && i < NC_CFG_MAX_TASKS; i++) {
            nc_task_cfg_t *t = &tasks->tasks[i];
            if (!t->aff[1]) {
                continue;
            }
            t->aff[1] = false;
            t->aff[0] = true;
            m.tasks++;
        }
    }
    return m;
}

nc_cfg_merge_t nc_cfg_merge_cores(int cores)
{
    return nc_cfg_merge_cores_in(&s_sys, &s_tasks, cores);
}

// ───────────────────────── 開機載入 ─────────────────────────

// 板級 wiring（build-time）當 base，用戶 hardware.json 逐欄位覆蓋。
// 物件遞迴合併；陣列／純量由用戶整個取代（wiring 的 list 不會被半套覆蓋）。
static void merge_obj(cJSON *dst, const cJSON *src)
{
    if (!cJSON_IsObject(dst) || !cJSON_IsObject(src)) {
        return;
    }
    const cJSON *it = NULL;
    cJSON_ArrayForEach(it, src) {
        cJSON *old = cJSON_GetObjectItemCaseSensitive(dst, it->string);
        if (old != NULL && cJSON_IsObject(old) && cJSON_IsObject(it)) {
            merge_obj(old, it);
        } else {
            cJSON *dup = cJSON_Duplicate(it, 1);
            if (dup == NULL) {
                continue;
            }
            if (old != NULL) {
                cJSON_ReplaceItemInObjectCaseSensitive(dst, it->string, dup);
            } else {
                cJSON_AddItemToObject(dst, it->string, dup);
            }
        }
    }
}

esp_err_t nc_cfg_boot_ex(const char *hw_base_json, size_t hw_base_len)
{
    bool exists = false;

    cfg_file_t *f = nc_cfg_open_ex("system", &exists);
    if (f != NULL) {
        (void)nc_cfg_apply_system(nc_cfg_root(f), &s_sys, &s_sys_stat);
        nc_cfg_close(f);
    } else {
        (void)nc_cfg_apply_system(NULL, &s_sys, &s_sys_stat);
        if (exists) {
            s_sys_stat.missing = 0;
            s_sys_stat.bad_json = 1;
        }
    }

    exists = false;
    cJSON *base = NULL;
    if (hw_base_json != NULL && hw_base_len > 0) {
        base = cJSON_ParseWithLength(hw_base_json, hw_base_len);
        if (base != NULL && !cJSON_IsObject(base)) {
            cJSON_Delete(base);
            base = NULL;
        }
        if (base == NULL) {
            ESP_LOGW(TAG, "wiring base JSON 解析失敗；只用用戶 hardware.json");
        }
    }
    f = nc_cfg_open_ex("hardware", &exists);
    cJSON *user = NULL;
    if (f != NULL) {
        user = cJSON_Duplicate(nc_cfg_root(f), 1);
        nc_cfg_close(f);
    }
    if (base != NULL) {
        if (user != NULL) {
            merge_obj(base, user);       // 用戶覆蓋板級 wiring
        }
        (void)nc_cfg_apply_hardware(base, &s_hw, &s_hw_stat);
    } else {
        (void)nc_cfg_apply_hardware(user, &s_hw, &s_hw_stat);
    }
    cJSON_Delete(user);
    cJSON_Delete(base);
    if (exists && user == NULL && f == NULL) {
        s_hw_stat.missing = 0;
        s_hw_stat.bad_json = 1;
    } else if (base != NULL) {
        s_hw_stat.missing = 0;
    } else if (nc_cfg_hw_has_port_defaults()) {
        // 沒有用戶 hardware.json，但這塊板有 generated 預設：不是 degraded。
        s_hw_stat.missing = 0;
    }

    exists = false;
    f = nc_cfg_open_ex("tasks", &exists);
    if (f != NULL) {
        (void)nc_cfg_apply_tasks(nc_cfg_root(f), &s_tasks, &s_tasks_stat);
        nc_cfg_close(f);
    } else {
        (void)nc_cfg_apply_tasks(NULL, &s_tasks, &s_tasks_stat);
        if (exists) {
            s_tasks_stat.missing = 0;
            s_tasks_stat.bad_json = 1;
        }
    }

    exists = false;
    f = nc_cfg_open_ex("resources", &exists);
    if (f != NULL) {
        (void)nc_cfg_apply_resources(nc_cfg_root(f), &s_resources, &s_resources_stat);
        nc_cfg_close(f);
    } else {
        (void)nc_cfg_apply_resources(NULL, &s_resources, &s_resources_stat);
        if (exists) {
            s_resources_stat.missing = 0;
            s_resources_stat.bad_json = 1;
        }
    }

    // runtime device 層：/data/config/driver.json（FAT 最高權威）。
    // 舊名 devices.json 仍然接受（2026-11-26 之前產生的機）；兩個都冇 → 回 build-time 預設。
    exists = false;
    f = nc_cfg_open_ex("driver", &exists);
    if (f == NULL && !exists) {
        f = nc_cfg_open_ex("devices", &exists);
    }
    if (f != NULL) {
        apply_devices(nc_cfg_root(f), &s_dev, &s_dev_stat);
        nc_cfg_close(f);
    } else {
        apply_devices(NULL, &s_dev, &s_dev_stat);
        if (exists) {
            s_dev_stat.missing = 0;
            s_dev_stat.bad_json = 1;
        }
    }

    s_loaded = true;

    ESP_LOGI(TAG, "system: links=%u routes=%u%s%s%s（def=%u inv=%u unk=%u）",
             (unsigned)s_sys.n_links, (unsigned)s_sys.n_routes,
             s_sys_stat.missing ? " 缺檔" : "",
             s_sys_stat.bad_json ? " 壞檔" : "",
             s_sys_stat.bad_version ? " 版本不符" : "",
             (unsigned)s_sys_stat.defaulted, (unsigned)s_sys_stat.invalid,
             (unsigned)s_sys_stat.unknown);
    // ETH 的「未寫」與「關閉」要分得出來：前者用內建腳位，後者真的不啟動。
    const char *eth_state = !s_hw.eth.present ? "未寫(內建)" : (s_hw.eth.enable ? "開" : "關");
    ESP_LOGI(TAG, "hardware: eth=%s driver=%s mdc=%d mdio=%d refclk=%d %s@%u；sdio=%u%s%s（def=%u inv=%u unk=%u）",
             eth_state,
             s_hw.eth.driver == NC_ETH_DRIVER_SPI ? "SPI" : "RMII",
             s_hw.eth.mdc, s_hw.eth.mdio, s_hw.eth.ref_clk,
             nc_cfg_phy_name(s_hw.eth.phy_type), (int)s_hw.eth.phy_addr,
             (unsigned)s_hw.n_sdio,
             s_hw_stat.missing ? " 缺檔" : "",
             s_hw_stat.bad_json ? " 壞檔" : "",
             (unsigned)s_hw_stat.defaulted, (unsigned)s_hw_stat.invalid,
             (unsigned)s_hw_stat.unknown);
    ESP_LOGI(TAG, "tasks: %u 條%s%s（def=%u inv=%u unk=%u）",
             (unsigned)s_tasks.n_tasks,
             s_tasks_stat.missing ? " 缺檔" : "",
             s_tasks_stat.bad_json ? " 壞檔" : "",
             (unsigned)s_tasks_stat.defaulted, (unsigned)s_tasks_stat.invalid,
             (unsigned)s_tasks_stat.unknown);
    if (!s_dev.present && s_dev_stat.bad_json) {
        // 壞檔 -> 回 build-time 預設；唔可以靜默（鐵律 9）。
        ESP_LOGW(TAG, "/data/config/driver.json 壞檔／讀唔到 → 回 build-time driver.json 預設");
    }
    if (s_dev.present) {
        ESP_LOGI(TAG, "devices: %s（led=%s px=%u lanes=%u backend=%s；未支援已開=%u）%s%s",
                 "/data/config/driver.json",
                 s_dev.led_decl ? (s_dev.led.enable ? "開" : "關") : "未宣告",
                 (unsigned)s_dev.led.px, (unsigned)s_dev.led.lanes, s_dev.led.fmt,
                 (unsigned)s_dev.n_unimpl,
                 s_dev_stat.bad_json ? " 壞檔" : "",
                 (s_dev_stat.defaulted || s_dev_stat.invalid) ? "（有欄位預設／不合法）" : "");
        for (uint8_t i = 0; i < s_dev.n_unimpl; i++) {
            ESP_LOGW(TAG, "devices: %s enable=1 但 firmware 未有 driver → 唔會生效"
                          "（腳位／bus 仍可在 hardware.json）", s_dev.unimpl[i].name);
        }
    }
    ESP_LOGI(TAG, "resources: %u 條%s%s（def=%u inv=%u unk=%u）",
             (unsigned)s_resources.n_res,
             s_resources_stat.missing ? " 缺檔" : "",
             s_resources_stat.bad_json ? " 壞檔" : "",
             (unsigned)s_resources_stat.defaulted, (unsigned)s_resources_stat.invalid,
             (unsigned)s_resources_stat.unknown);
    return ESP_OK;
}

// ── Task F：cfg 開機 cache（/data/cache/cfg.ncst）────────────────────
// 範圍：只 cache cfg 一個 domain。raw hash 照舊喺 nc_cfg_raw_hash_begin/end
// 之間由 prefetch feed（NCSTATE 的 FILE_FP 照用）；key 對得上就跳過 5 份 JSON 的
// cJSON parse，直接還原 typed struct＋stats；key 唔夾／檔案壞／version 唔同 → miss
// （照舊 parse，然後覆寫 cache）。cache 只係加速，冇 cache 都完全正常。
//
// payload 只可以係「parse 完、套 state／merge_cores／CID 之前」嘅 base structs：
//   · s_sys／s_tasks 之後會被 nc_state_apply_to_cfg()（RAM override）同
//     nc_cfg_merge_cores()（單核 decode1→decode0、affinity 搬核）改；
//   · s_hw／s_dev 亦會被 state override 改。
//   以前背景 tick 直接讀 s_* → 會把「已套 state／已合併」嘅結果寫入 cache，
//   下次開機再套一次（或者換核數／改 state 後結果錯）。所以喺 cfg_boot_cached()
//   parse 成功後即刻 serialize 一份 snapshot，tick 只寫 snapshot，唔再摸 s_*。
//   CFG_CACHE_VER 1→2：舊 v1 可能含污染 payload，自動 miss 重建。
//   統一字典 fixed CFG：背景寫成功／開機 cache HIT（load 驗證過）之後 touch
//   （source_fp = key_all、payload_ver = CFG_CACHE_VER、payload_crc = header payload CRC）。
#if defined(ESP_PLATFORM)
#define CFG_CACHE_PATH "/data/cache/cfg.ncst"
#define CFG_CACHE_TMP  CFG_CACHE_PATH ".tmp"
#define CFG_CACHE_VER  2u
#define CFG_CACHE_NF   10           // 5 structs + 5 stats
#define CFG_CACHE_WRITE_TRIES 3u    // 背景寫失敗最多試 3 次（每次 heartbeat 一次）

typedef struct {
    uint8_t  magic[8];
    uint16_t ver;
    uint16_t hdr_size;
    uint32_t key_all;
    uint32_t key_hw_drv;
    uint32_t n_files;
    uint32_t payload_bytes;
    uint32_t total_bytes;
    uint32_t crc;
    uint32_t sizes[CFG_CACHE_NF];
} cfg_cache_hdr_t;

static const uint8_t k_cfg_cache_magic[8] = { 'N', 'C', 'C', 'F', 'G', 'C', 0, 0 };

static uint32_t cfg_cache_crc32(const void *data, size_t n)
{
    const uint8_t *p = (const uint8_t *)data;
    uint32_t crc = 0xFFFFFFFFu;
    for (size_t i = 0; i < n; i++) {
        crc ^= p[i];
        for (int b = 0; b < 8; b++) {
            crc = (crc >> 1) ^ (0xEDB88320u & (uint32_t)(-(int32_t)(crc & 1u)));
        }
    }
    return ~crc;
}

static void cfg_cache_sizes(uint32_t out[CFG_CACHE_NF])
{
    out[0] = (uint32_t)sizeof(nc_system_cfg_t);
    out[1] = (uint32_t)sizeof(nc_tasks_cfg_t);
    out[2] = (uint32_t)sizeof(nc_resources_cfg_t);
    out[3] = (uint32_t)sizeof(nc_hardware_cfg_t);
    out[4] = (uint32_t)sizeof(nc_devices_cfg_t);
    for (int i = 5; i < CFG_CACHE_NF; i++) {
        out[i] = (uint32_t)sizeof(nc_cfg_stat_t);
    }
}

static void cfg_cache_pack(uint8_t *p, size_t *off, const void *src, size_t n)
{
    memcpy(p + *off, src, n);
    *off += n;
}

static void cfg_cache_unpack(const uint8_t *p, size_t *off, void *dst, size_t n)
{
    memcpy(dst, p + *off, n);
    *off += n;
}

static uint32_t cfg_cache_payload_bytes(void)
{
    uint32_t sz[CFG_CACHE_NF];
    cfg_cache_sizes(sz);
    uint32_t sum = 0;
    for (int i = 0; i < CFG_CACHE_NF; i++) {
        sum += sz[i];
    }
    return sum;
}

// parse 完嘅 base structs → 連續 payload（次序要同 cfg_cache_load 嘅 unpack 一致）。
static void cfg_cache_pack_all(uint8_t *p)
{
    size_t off = 0;
    cfg_cache_pack(p, &off, &s_sys, sizeof s_sys);
    cfg_cache_pack(p, &off, &s_tasks, sizeof s_tasks);
    cfg_cache_pack(p, &off, &s_resources, sizeof s_resources);
    cfg_cache_pack(p, &off, &s_hw, sizeof s_hw);
    cfg_cache_pack(p, &off, &s_dev, sizeof s_dev);
    cfg_cache_pack(p, &off, &s_sys_stat, sizeof s_sys_stat);
    cfg_cache_pack(p, &off, &s_tasks_stat, sizeof s_tasks_stat);
    cfg_cache_pack(p, &off, &s_resources_stat, sizeof s_resources_stat);
    cfg_cache_pack(p, &off, &s_hw_stat, sizeof s_hw_stat);
    cfg_cache_pack(p, &off, &s_dev_stat, sizeof s_dev_stat);
}

// 開機 miss 路徑嘅 base snapshot：背景寫只讀呢份，唔再讀會被 state／merge／CID 改嘅 s_*。
typedef struct {
    uint8_t *buf;          // malloc；寫完／放棄就 free
    size_t   len;
    uint32_t key_all;
    uint32_t key_hw_drv;
    uint16_t n_files;
    uint8_t  tries;        // 已失敗次數（有限重試）
} cfg_cache_snap_t;
static cfg_cache_snap_t s_cfg_cache_snap;

static void cfg_cache_snapshot_clear(void)
{
    free(s_cfg_cache_snap.buf);
    memset(&s_cfg_cache_snap, 0, sizeof s_cfg_cache_snap);
}

// 喺 nc_cfg_boot_ex() 成功之後、caller 套 state／merge／CID 之前呼叫。
static bool cfg_cache_snapshot_capture(void)
{
    cfg_cache_snapshot_clear();
    const uint32_t sum = cfg_cache_payload_bytes();
    if (sum == 0 || sum > 32 * 1024) {
        return false;
    }
    uint8_t *buf = malloc(sum);
    if (buf == NULL) {
        return false;
    }
    cfg_cache_pack_all(buf);
    s_cfg_cache_snap.buf = buf;
    s_cfg_cache_snap.len = sum;
    s_cfg_cache_snap.key_all = s_cfg_cache_save_key_all;
    s_cfg_cache_snap.key_hw_drv = s_cfg_cache_save_key_hw;
    s_cfg_cache_snap.n_files = s_cfg_cache_save_nfiles;
    s_cfg_cache_snap.tries = 0;
    return true;
}

static bool cfg_cache_load(void)
{
    FILE *f = fopen(CFG_CACHE_PATH, "rb");
    if (f == NULL) {
        return false;
    }
    if (fseek(f, 0, SEEK_END) != 0) {
        fclose(f);
        return false;
    }
    const long fsz = ftell(f);
    if (fsz < (long)sizeof(cfg_cache_hdr_t) || fsz > 64 * 1024) {
        fclose(f);
        return false;
    }
    rewind(f);
    cfg_cache_hdr_t h;
    if (fread(&h, 1, sizeof h, f) != sizeof h) {
        fclose(f);
        return false;
    }
    uint32_t want_sizes[CFG_CACHE_NF];
    cfg_cache_sizes(want_sizes);
    uint64_t sum = 0;
    for (int i = 0; i < CFG_CACHE_NF; i++) {
        sum += want_sizes[i];
    }
    bool ok = (memcmp(h.magic, k_cfg_cache_magic, 8) == 0) &&
              (h.ver == CFG_CACHE_VER) && (h.hdr_size == sizeof h) &&
              (h.total_bytes == (uint32_t)fsz) &&
              (h.payload_bytes == (uint32_t)(h.total_bytes - sizeof h)) &&
              (sum == h.payload_bytes) &&
              (h.key_all == nc_cfg_raw_hash()) &&
              (h.key_hw_drv == nc_cfg_raw_hash_hw_drv()) &&
              (h.n_files == nc_cfg_raw_hash_files());
    for (int i = 0; ok && i < CFG_CACHE_NF; i++) {
        ok = (h.sizes[i] == want_sizes[i]);
    }
    if (!ok) {
        fclose(f);
        return false;
    }
    uint8_t *buf = malloc(h.payload_bytes);
    if (buf == NULL || fread(buf, 1, h.payload_bytes, f) != h.payload_bytes) {
        free(buf);
        fclose(f);
        return false;
    }
    fclose(f);
    if (cfg_cache_crc32(buf, h.payload_bytes) != h.crc) {
        free(buf);
        ESP_LOGW(TAG, "cfg cache CRC 唔夾 → 忽略並重建");
        return false;
    }
    size_t off = 0;
    cfg_cache_unpack(buf, &off, &s_sys, sizeof s_sys);
    cfg_cache_unpack(buf, &off, &s_tasks, sizeof s_tasks);
    cfg_cache_unpack(buf, &off, &s_resources, sizeof s_resources);
    cfg_cache_unpack(buf, &off, &s_hw, sizeof s_hw);
    cfg_cache_unpack(buf, &off, &s_dev, sizeof s_dev);
    cfg_cache_unpack(buf, &off, &s_sys_stat, sizeof s_sys_stat);
    cfg_cache_unpack(buf, &off, &s_tasks_stat, sizeof s_tasks_stat);
    cfg_cache_unpack(buf, &off, &s_resources_stat, sizeof s_resources_stat);
    cfg_cache_unpack(buf, &off, &s_hw_stat, sizeof s_hw_stat);
    cfg_cache_unpack(buf, &off, &s_dev_stat, sizeof s_dev_stat);
    free(buf);
    if (off != h.payload_bytes) {
        return false;
    }
    // 統一字典 fixed CFG：cache HIT（header key／size／CRC 全部驗過）→ touch。
    (void)nc_cache_dict_touch(NC_CACHE_KIND_CFG, 0, h.key_all, (uint8_t)CFG_CACHE_VER,
                              NC_CACHE_TBL_VALID, h.crc);
    return true;
}

static bool cfg_cache_save(const cfg_cache_snap_t *snap)
{
    if (snap == NULL || snap->buf == NULL || snap->len == 0) {
        return false;
    }
    uint32_t sz[CFG_CACHE_NF];
    cfg_cache_sizes(sz);
    uint64_t sum = 0;
    for (int i = 0; i < CFG_CACHE_NF; i++) {
        sum += sz[i];
    }
    if (sum != (uint64_t)snap->len || sum > 32 * 1024) {
        return false;
    }
    const uint8_t *payload = snap->buf;

    cfg_cache_hdr_t h;
    memset(&h, 0, sizeof h);
    memcpy(h.magic, k_cfg_cache_magic, 8);
    h.ver = CFG_CACHE_VER;
    h.hdr_size = (uint16_t)sizeof h;
    h.key_all = snap->key_all;
    h.key_hw_drv = snap->key_hw_drv;
    h.n_files = snap->n_files;
    h.payload_bytes = (uint32_t)sum;
    h.total_bytes = (uint32_t)(sizeof h + sum);
    h.crc = cfg_cache_crc32(payload, (size_t)sum);
    for (int i = 0; i < CFG_CACHE_NF; i++) {
        h.sizes[i] = sz[i];
    }

    const int64_t s0 = esp_timer_get_time();
    (void)mkdir("/data/cache", 0777);
    const int64_t s1 = esp_timer_get_time();
    bool ok = false;
    FILE *f = fopen(CFG_CACHE_TMP, "wb");
    const int64_t s2 = esp_timer_get_time();
    int64_t s3 = s2, s4 = s2, s5 = s2, s6 = s2, s7 = s2, s8 = s2, s9 = s2;
    if (f != NULL) {
        // cache 係可重建（非權威）；唔做 fsync，避免 FAT flush 令 miss boot 慢。
        // 寫到一半斷電 → header/CRC 驗證失敗 → 下次當 miss 重建，唔影響 config 本身。
        ok = (fwrite(&h, 1, sizeof h, f) == sizeof h);
        s3 = esp_timer_get_time();
        ok = ok && (fwrite(payload, 1, (size_t)sum, f) == (size_t)sum);
        s4 = esp_timer_get_time();
        ok = ok && (fflush(f) == 0);
        s5 = esp_timer_get_time();
        if (fclose(f) != 0) {
            ok = false;
        }
        s6 = esp_timer_get_time();
        if (ok) {
            // remove→rename：FatFs rename 唔覆蓋既有檔，所以先移除主檔。
            // remove 失敗而舊檔仲在（stat 得到）就唔硬 rename —— 唔好當舊檔已清走。
            // 用 stat 而唔用 errno：VFS 對「本來就冇檔」嘅 error code 唔一定係 ENOENT。
            if (remove(CFG_CACHE_PATH) != 0) {
                struct stat st;
                if (stat(CFG_CACHE_PATH, &st) == 0) {
                    ok = false;
                }
            }
            if (ok) {
                s7 = esp_timer_get_time();
                if (rename(CFG_CACHE_TMP, CFG_CACHE_PATH) != 0) {
                    ok = false;
                }
                s8 = esp_timer_get_time();
            }
        }
        if (!ok) {
            (void)remove(CFG_CACHE_TMP);   // 失敗一定清 tmp，唔留半成品
            s9 = esp_timer_get_time();
        } else {
            s9 = s8;                       // 成功：fail 步驟 = 0（以前會印成負數 cast 嘅巨數）
        }
    } else {
        (void)remove(CFG_CACHE_TMP);       // 開唔到 tmp 都清走可能殘留嘅半成品
    }
    if (!ok) {
        // 主檔如果已經消失（remove 成功但 rename 失敗／本來就冇），manifest 唔可以
        // 留住舊 SET（ghost）。成功路徑由 caller note_file；失敗呢度只負責 forget。
        struct stat st;
        if (stat(CFG_CACHE_PATH, &st) != 0) {
            nc_cache_tbl_forget_file("/cache/cfg.ncst");
        }
    }
    s_cfg_cache_wstep[0] = (uint32_t)(s1 - s0);
    s_cfg_cache_wstep[1] = (uint32_t)(s2 - s1);
    s_cfg_cache_wstep[2] = (uint32_t)(s3 - s2);
    s_cfg_cache_wstep[3] = (uint32_t)(s4 - s3);
    s_cfg_cache_wstep[4] = (uint32_t)(s5 - s4);
    s_cfg_cache_wstep[5] = (uint32_t)(s6 - s5);
    s_cfg_cache_wstep[6] = (uint32_t)(s7 - s6);
    s_cfg_cache_wstep[7] = (uint32_t)(s8 - s7);
    ESP_LOGI(TAG, "cfg cache write：mkdir=%u open=%u hdr=%u data=%u flush=%u close=%u rm=%u rename=%u fail=%u（total=%u us，%s）",
             (unsigned)(s1 - s0), (unsigned)(s2 - s1), (unsigned)(s3 - s2),
             (unsigned)(s4 - s3), (unsigned)(s5 - s4), (unsigned)(s6 - s5),
             (unsigned)(s7 - s6), (unsigned)(s8 - s7), (unsigned)(s9 - s8),
             (unsigned)(esp_timer_get_time() - s0), ok ? "ok" : "FAIL");
    return ok;
}

static esp_err_t cfg_boot_cached(void)
{
    s_cfg_cache_hit = 0;
    s_cfg_cache_raw_us = 0;
    s_cfg_cache_parse_us = 0;
    s_cfg_cache_blob_us = 0;
    s_cfg_cache_load_us = 0;
    s_cfg_cache_write_us = 0;
    s_cfg_cache_pending = 0;
    cfg_cache_snapshot_clear();
    memset(s_cfg_cache_wstep, 0, sizeof s_cfg_cache_wstep);

    const int64_t t0 = esp_timer_get_time();
    (void)nc_cfg_raw_prefetch();
    const int64_t t1 = esp_timer_get_time();
    s_cfg_cache_raw_us = (uint32_t)(t1 - t0);
    // 記住今次開機 raw hash：miss 之後背景寫 cache 要用返同一組（config 檔案可能
    // 喺 boot 之後被 cid／tasks 自動補值改動，背景寫嘅 key 必須係 parse 時嗰組）。
    s_cfg_cache_save_key_all = nc_cfg_raw_hash();
    s_cfg_cache_save_key_hw = nc_cfg_raw_hash_hw_drv();
    s_cfg_cache_save_nfiles = nc_cfg_raw_hash_files();

    const bool hit = cfg_cache_load();
    const int64_t t2 = esp_timer_get_time();
    if (hit) {
        s_cfg_cache_hit = 1;
        s_cfg_cache_load_us = (uint32_t)(t2 - t1);
        s_cfg_cache_blob_us = s_cfg_cache_load_us;
        s_loaded = true;
        nc_cfg_raw_prefetch_release();
        ESP_LOGI(TAG, "cfg cache HIT：raw=%u us、blob=%u us、合計≈%u us（跳過 cJSON parse；key=0x%08x）",
                 (unsigned)s_cfg_cache_raw_us, (unsigned)s_cfg_cache_blob_us,
                 (unsigned)(esp_timer_get_time() - t0), (unsigned)nc_cfg_raw_hash());
        return ESP_OK;
    }

    const int64_t t3 = esp_timer_get_time();
    const esp_err_t e = nc_cfg_boot_ex(NULL, 0);
    const int64_t t4 = esp_timer_get_time();
    s_cfg_cache_parse_us = (uint32_t)(t4 - t3);
    nc_cfg_raw_prefetch_release();

    // Task F：parse 完、caller 套 state／merge_cores／CID 之前，即刻 serialize base structs。
    // 背景 tick 只可以寫呢份 snapshot，唔可以再讀會被 mutate 嘅 s_*。
    const bool snap_ok = (e == ESP_OK) && cfg_cache_snapshot_capture();

    s_cfg_cache_load_us = (uint32_t)(t2 - t1);
    s_cfg_cache_blob_us = s_cfg_cache_load_us;
    s_cfg_cache_pending = snap_ok ? 1u : 0u;   // 背景寫（nc_cfg_cache_tick）；唔阻開機
    ESP_LOGI(TAG, "cfg cache MISS：raw=%u us、parse=%u us、load=%u us（%s；key=0x%08x）",
             (unsigned)s_cfg_cache_raw_us, (unsigned)s_cfg_cache_parse_us,
             (unsigned)s_cfg_cache_load_us,
             snap_ok ? "cache 排隊背景寫" : "snapshot 配置失敗 → 唔寫 cache",
             (unsigned)nc_cfg_raw_hash());
    return e;
}

// main 每秒 heartbeat 叫：miss 之後寫 cache（~250 ms FAT 寫，唔放喺開機路徑）。
// 失敗會保留 pending 有限次重試（CFG_CACHE_WRITE_TRIES）；成功先 note_file。
void nc_cfg_cache_tick(void)
{
    if (!s_cfg_cache_pending) {
        return;
    }
    if (s_cfg_cache_snap.buf == NULL) {
        // 冇 snapshot（boot 時 malloc 失敗）→ 唔可以退返去讀 s_*（已被 state／merge／CID 改過）。
        s_cfg_cache_pending = 0;
        return;
    }
    const int64_t t0 = esp_timer_get_time();
    const bool saved = cfg_cache_save(&s_cfg_cache_snap);
    const int64_t t1 = esp_timer_get_time();
    s_cfg_cache_write_us = (uint32_t)(t1 - t0);
    s_cfg_cache_blob_us = s_cfg_cache_load_us + s_cfg_cache_write_us;
    if (saved) {
        const uint32_t crc = cfg_cache_crc32(s_cfg_cache_snap.buf, s_cfg_cache_snap.len);
        s_cfg_cache_pending = 0;
        nc_cache_tbl_note_file("/cache/cfg.ncst");   // 成功寫入才 note（自動入 NCMANIF）
        // 統一字典 fixed CFG：背景寫成功 → touch（同 header 一樣嘅 payload CRC）。
        (void)nc_cache_dict_touch(NC_CACHE_KIND_CFG, 0, s_cfg_cache_snap.key_all,
                                  (uint8_t)CFG_CACHE_VER, NC_CACHE_TBL_VALID, crc);
        cfg_cache_snapshot_clear();
        ESP_LOGI(TAG, "cfg cache 背景寫：%u us（已寫入）", (unsigned)s_cfg_cache_write_us);
        return;
    }
    s_cfg_cache_snap.tries++;
    if (s_cfg_cache_snap.tries < CFG_CACHE_WRITE_TRIES) {
        ESP_LOGW(TAG, "cfg cache 背景寫失敗（第 %u/%u 次）→ 下次 heartbeat 重試（pending 保留）",
                 (unsigned)s_cfg_cache_snap.tries, (unsigned)CFG_CACHE_WRITE_TRIES);
        return;
    }
    s_cfg_cache_pending = 0;
    cfg_cache_snapshot_clear();
    ESP_LOGW(TAG, "cfg cache 背景寫失敗 %u 次 → 放棄（cache 只係加速；下次開機 miss 重建）",
             (unsigned)CFG_CACHE_WRITE_TRIES);
}
#else
void nc_cfg_cache_tick(void) { }
#endif  // ESP_PLATFORM

void nc_cfg_cache_info(uint32_t *hit, uint32_t *raw_us, uint32_t *parse_us, uint32_t *blob_us)
{
    if (hit != NULL) *hit = s_cfg_cache_hit;
    if (raw_us != NULL) *raw_us = s_cfg_cache_raw_us;
    if (parse_us != NULL) *parse_us = s_cfg_cache_parse_us;
    if (blob_us != NULL) *blob_us = s_cfg_cache_blob_us;
}

void nc_cfg_json(char *buf, size_t cap)
{
    if (buf == NULL || cap == 0) {
        return;
    }
    uint32_t chit = 0, craw = 0, cparse = 0, cblob = 0;
    nc_cfg_cache_info(&chit, &craw, &cparse, &cblob);
    snprintf(buf, cap,
             "{\"sys\":{\"miss\":%u,\"bad\":%u,\"ver\":%u,\"def\":%u,\"inv\":%u,\"unk\":%u},"
             "\"tasks\":{\"miss\":%u,\"bad\":%u,\"ver\":%u,\"def\":%u,\"inv\":%u,\"unk\":%u},"
             "\"res\":{\"miss\":%u,\"bad\":%u,\"ver\":%u,\"def\":%u,\"inv\":%u,\"unk\":%u},"
             "\"hw\":{\"miss\":%u,\"bad\":%u,\"ver\":%u,\"def\":%u,\"inv\":%u,\"unk\":%u},"
             "\"cache\":{\"hit\":%u,\"raw_us\":%u,\"parse_us\":%u,\"load_us\":%u,\"write_us\":%u,"
             "\"pending\":%u,\"wstep\":[%u,%u,%u,%u,%u,%u,%u,%u]}}",
             (unsigned)s_sys_stat.missing, (unsigned)s_sys_stat.bad_json,
             (unsigned)s_sys_stat.bad_version, (unsigned)s_sys_stat.defaulted,
             (unsigned)s_sys_stat.invalid, (unsigned)s_sys_stat.unknown,
             (unsigned)s_tasks_stat.missing, (unsigned)s_tasks_stat.bad_json,
             (unsigned)s_tasks_stat.bad_version, (unsigned)s_tasks_stat.defaulted,
             (unsigned)s_tasks_stat.invalid, (unsigned)s_tasks_stat.unknown,
             (unsigned)s_resources_stat.missing, (unsigned)s_resources_stat.bad_json,
             (unsigned)s_resources_stat.bad_version, (unsigned)s_resources_stat.defaulted,
             (unsigned)s_resources_stat.invalid, (unsigned)s_resources_stat.unknown,
             (unsigned)s_hw_stat.missing, (unsigned)s_hw_stat.bad_json,
             (unsigned)s_hw_stat.bad_version, (unsigned)s_hw_stat.defaulted,
             (unsigned)s_hw_stat.invalid, (unsigned)s_hw_stat.unknown,
             (unsigned)chit, (unsigned)craw, (unsigned)cparse,
             (unsigned)s_cfg_cache_load_us, (unsigned)s_cfg_cache_write_us,
             (unsigned)s_cfg_cache_pending,
             (unsigned)s_cfg_cache_wstep[0], (unsigned)s_cfg_cache_wstep[1],
             (unsigned)s_cfg_cache_wstep[2], (unsigned)s_cfg_cache_wstep[3],
             (unsigned)s_cfg_cache_wstep[4], (unsigned)s_cfg_cache_wstep[5],
             (unsigned)s_cfg_cache_wstep[6], (unsigned)s_cfg_cache_wstep[7]);
}
