// nc_plugin_wamr_stub.c — 非 S3（P4／C3）測試建置的 WAMR 佔位 backend。
//
// 為什麼要這支：WAMR 的 IDF 依賴只喺 esp32s3 fetch（components/sw/plugin/
// idf_component.yml 的 rule），但 `ncm`／`test_ncm_action` 喺 **所有** target 的
// 測試建置都會 link plugin。冇這支 → P4 的 `--tests` configure 直接失敗
// （Failed to resolve component 'espressif__wasm-micro-runtime'）。
//
// 語義：**明確不支援**，唔係靜默當成功。
//   · nc_plugin_wamr_backend() 回 NULL → ncm 的 set_backend(NULL) 係「清 backend」，
//     開機會印一行 W；有 .nct／.nce 時 open 會失敗並印原因，唔會假裝跑得到。
//   · last_error／open_info 回固定的 "unsupported target"，令 STATUS／log 講得清。
//
// 將來 P4 的 AOT 路徑驗好之後，正確做法是改 idf_component.yml 的 rule ＋
// 這支 CMakeLists 的 target 判斷，而不是在這支加功能。
#include "sdkconfig.h"   // CONFIG_IDF_TARGET（log 用）；repo 慣例：最先 include

#include "nc_plugin.h"

#include "esp_log.h"

static const char *TAG = "plugin";

const nc_plugin_backend_t *nc_plugin_wamr_backend(void)
{
    static bool warned;
    if (!warned) {
        warned = true;
        ESP_LOGW(TAG, "WAMR 只喺 esp32s3 建置（此 target=%s）→ 冇插件 backend；"
                      "模組可以掃描／登記，但唔會跑", CONFIG_IDF_TARGET);
    }
    return NULL;
}

const char *nc_plugin_wamr_last_error(void)
{
    return "unsupported target";
}

const char *nc_plugin_wamr_open_info(void)
{
    return "unsupported target";
}
