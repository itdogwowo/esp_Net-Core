// loop 的執行層：建立 FreeRTOS task、跑使用者迴圈、停止。
// 這是「任務管理器代管」的實際所在 —— 使用者只寫 fn(arg)，不碰 xTaskCreate。
#include "nc_task_priv.h"
#include "nc_prio.h"

#include <string.h>

#include "esp_log.h"
#include "esp_task_wdt.h"
#include "freertos/idf_additions.h"

static const char *TAG = "task";

// 讓 nc_task_exit_requested() 能用「目前 task 的 handle」反查。
static nc_task_rt_t *volatile s_active[NC_TASK_MAX * NC_TASK_LOOPS_MAX];

static void active_put(nc_task_rt_t *rt)
{
    for (size_t i = 0; i < sizeof(s_active) / sizeof(s_active[0]); i++) {
        if (s_active[i] == NULL) {
            s_active[i] = rt;
            return;
        }
    }
}

static void active_del(nc_task_rt_t *rt)
{
    for (size_t i = 0; i < sizeof(s_active) / sizeof(s_active[0]); i++) {
        if (s_active[i] == rt) {
            s_active[i] = NULL;
            return;
        }
    }
}

static nc_task_rt_t *active_by_handle(TaskHandle_t h)
{
    for (size_t i = 0; i < sizeof(s_active) / sizeof(s_active[0]); i++) {
        nc_task_rt_t *rt = s_active[i];
        if (rt != NULL && rt->handle == h) {
            return rt;
        }
    }
    return NULL;
}

// 每一輪：執行 fn → 依 period 延遲 → 看有沒有被要求結束。
// 使用者要停止就在自己的 fn 裡呼叫 nc_task_exit_requested() 後返回。
// 注意：這裡刻意不做任何統計。decode 那種 for(;;) 的 loop 永遠不會返回，
// 在外層計數只會得到 0，做成一個「看起來有、其實冇量到」的假指標。
static void trampoline(void *arg)
{
    nc_task_rt_t *rt = (nc_task_rt_t *)arg;
    const nc_task_loop_t *d = rt->def;

    // 系統級 Task WDT：loop 自己聲明 watchdog=true 才訂閱。TWDT timeout 用
    // sdkconfig 的 CONFIG_ESP_TASK_WDT_TIMEOUT_S（5 s）＋PANIC=y。唔用
    // 計時器任務：IDF 內建；冇 reset = panic → boot 返正常。
    // 注意：trampoline 每輪都會 reset（短 fn + period 的 loop 靠呢度）；
    // for(;;) 長 loop 就要自己 call nc_task_beat()（見下面）。
    if (rt->watchdog) {
        const esp_err_t we = esp_task_wdt_add(NULL);
        if (we == ESP_OK) rt->wd_subscribed = true;
        else ESP_LOGW(TAG, "loop [%s] esp_task_wdt_add：%s", d->name, esp_err_to_name(we));
    }

    while (!rt->exit_req) {
        if (rt->wd_subscribed) {
            (void)esp_task_wdt_reset();   // 每一輪開始；長 loop 的 nc_task_beat 會再 reset
        }
        if (rt->enabled && d->fn != NULL) {
            rt->beats++;            // 心跳：只係一個原子遞增（4 B）
            d->fn(d->arg);
        }
        if (d->run_once) {
            break;
        }
        if (d->period_ms != 0) {
            vTaskDelay(pdMS_TO_TICKS(d->period_ms));
        } else if (!rt->enabled) {
            vTaskDelay(pdMS_TO_TICKS(10));   // 停用又沒有節奏 → 不要空轉
        }
    }

    if (rt->wd_subscribed) {
        (void)esp_task_wdt_delete(NULL);
        rt->wd_subscribed = false;
    }
    active_del(rt);
    rt->started = false;
    rt->exited = true;
    rt->handle = NULL;
    ESP_LOGI(TAG, "loop [%s] 結束", d->name ? d->name : "?");
    vTaskDelete(NULL);
}

esp_err_t nc_task_rt_start(nc_task_rt_t *rt)
{
    if (rt == NULL || rt->def == NULL || rt->def->name == NULL || rt->def->fn == NULL) {
        return ESP_ERR_INVALID_ARG;
    }
    if (rt->started) {
        return ESP_OK;
    }

    rt->exit_req = false;
    rt->exited = false;
    active_put(rt);

    // 優先級由管理器治理（見 nc_prio.h）：保留區 7–15 只准 NC 核心（SYSTEM）用。
    // 租戶（NORMAL／EFFECT）就算寫錯都會被夾到 NC_PRIO_OTHERS_MAX，並印警告 ——
    // 唔可以靜靜讓未來某個任務把核心擠掉（症狀只會是「偶爾慢」，極難查）。
    uint32_t prio = (rt->prio_override >= 0) ? (uint32_t)rt->prio_override
                                             : rt->def->prio;
    if (rt->kind != NC_TASK_SYSTEM && prio >= NC_PRIO_BAND_MIN) {
        ESP_LOGW(TAG, "loop [%s] prio %u 落入保留區（%d–%d）→ 夾到 %u",
                 rt->def->name, (unsigned)prio, NC_PRIO_BAND_MIN, NC_PRIO_BAND_MAX,
                 NC_PRIO_OTHERS_MAX);
        prio = NC_PRIO_OTHERS_MAX;
    }

    BaseType_t ok;
    if (rt->def->stack_in_ext) {
        ok = xTaskCreatePinnedToCoreWithCaps(trampoline, rt->def->name,
                                             rt->def->stack, rt, prio, &rt->handle,
                                             (BaseType_t)rt->core,
                                             MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    } else if (rt->core == NC_TASK_CORE_ANY) {
        ok = xTaskCreate(trampoline, rt->def->name, rt->def->stack, rt, prio, &rt->handle);
    } else {
        ok = xTaskCreatePinnedToCore(trampoline, rt->def->name, rt->def->stack, rt,
                                     prio, &rt->handle, rt->core);
    }
    if (ok != pdPASS) {
        active_del(rt);
        rt->handle = NULL;
        ESP_LOGE(TAG, "loop [%s] 建立失敗（stack=%u）", rt->def->name,
                 (unsigned)rt->def->stack);
        return ESP_ERR_NO_MEM;
    }
    rt->started = true;
    rt->core = (int)xTaskGetCoreID(rt->handle);   // CORE_ANY 喺呢度定案
    ESP_LOGI(TAG, "loop [%s] L%d → core %d", rt->def->name, rt->def->layer,
             rt->core);
    return ESP_OK;
}

esp_err_t nc_task_rt_stop(nc_task_rt_t *rt, uint32_t wait_ms)
{
    if (rt == NULL) {
        return ESP_ERR_INVALID_ARG;
    }
    if (!rt->started) {
        return ESP_OK;
    }
    rt->exit_req = true;

    uint32_t waited = 0;
    while (rt->started && waited < wait_ms) {
        vTaskDelay(pdMS_TO_TICKS(10));
        waited += 10;
    }
    if (rt->started) {
        ESP_LOGW(TAG, "loop [%s] 沒有在 %u ms 內結束（沒有呼叫 nc_task_exit_requested？）",
                 rt->def->name ? rt->def->name : "?", (unsigned)wait_ms);
        return ESP_ERR_TIMEOUT;
    }
    return ESP_OK;
}

static volatile uint8_t s_core_pause;              // bit0/bit1
static TaskHandle_t s_core_pause_owner;            // 申請者（自己嗰核唔收慢）

bool nc_task_core_pause_hold(uint32_t core_mask)
{
    const uint8_t mask = (uint8_t)(core_mask & 0x3u);
    if (mask == 0) {
        return false;
    }
    if ((s_core_pause & mask) != 0) {
        return false;                 // 已經有人 hold 住（排他）
    }
    s_core_pause_owner = xTaskGetCurrentTaskHandle();
    s_core_pause |= mask;
    return true;
}

void nc_task_core_pause_release(uint32_t core_mask)
{
    const uint8_t mask = (uint8_t)(core_mask & 0x3u);
    if (s_core_pause_owner != xTaskGetCurrentTaskHandle()) {
        return;                       // 只有申請者可以交還
    }
    s_core_pause &= (uint8_t)~mask;
    if (s_core_pause == 0) {
        s_core_pause_owner = NULL;
    }
}

void nc_task_beat(void)
{
    nc_task_rt_t *rt = active_by_handle(xTaskGetCurrentTaskHandle());
    if (rt != NULL) {
        rt->beats++;
        if (rt->wd_subscribed) {
            (void)esp_task_wdt_reset();
        }
    }
    // 核心讓路閘：有人 hold 住我呢個核 → 收慢 10 ms/圈（申請者自己唔受影響）。
    const uint8_t bit = (uint8_t)(1u << (xPortGetCoreID() & 1));
    if ((s_core_pause & bit) != 0 && s_core_pause_owner != xTaskGetCurrentTaskHandle()) {
        vTaskDelay(pdMS_TO_TICKS(10));
    }
}

bool nc_task_rt_exit_requested(void)
{
    nc_task_rt_t *rt = active_by_handle(xTaskGetCurrentTaskHandle());
    return rt != NULL && rt->exit_req;
}
