# State manager／producer ownership 下一階段草案

> **狀態：草案，未實作；等用家拍板方向。** 2026-12-15。
> 目的：回應「所有成員可以讀 state status；每個 task 標明可控制範圍；每個參數只有
> 一個 producer」。呢份只係方向＋接口提案，唔係現況描述；現況證據見 §1／§6。
> 對應 cache 系統已另行收尾（`status.md` §7.783）；**cache dictionary 嘅 owner 同
> 呢個 state producer 係兩套唔同嘅概念，唔好纏埋**（§5）。
>
> **2026-12-16 現況更新**：模式生命週期 `nc_px_content`（含播放佇列、on_end、六條
> 模式指令）已由 `pixel_effect_task` 搬入 **`render_task`**；步數權威係 paint commit
> （ring `mode/step` metadata），render push loop 用 observed step 發布下一個 mode。
> 下面草案的 `content` producer 目前對應 **`render_task` 的 mode manager**
> （`pixel_effect_task` 只做 aprog）；producer id 要唔要併入 `render` 仍然係 Phase 1
> 前要拍板嘅事。詳見 [`../03_notes/mode-frame-tag-consensus.md`](../03_notes/mode-frame-tag-consensus.md)。

## 0.0 接手摘要（2026-12-15，下一個對話框用）

- **Cache 階段已收尾**：`status.md` §7.783／§7.784；冇 mandatory 下一步；未做嘅只係
  backlog（LRU 新制自然觸發、store／schedule 真資料、fault injection／大 layout SHA、
  上傳偶發、pixel boot 掃 JSON、Web verify 深度）同 **push**（未推）。
- **下一階段由 Phase 1 開始**（唔改行為）：schema ownership manifest＋生成 C 表、
  `nc_state_read()`／status、task `controls[]` claim、shadow audit、`state` 變成所有
  runtime component 可讀依賴、修 `state_dump.py`／`state_budget.py` header drift。
- **建議默認（未拍板，可改）**：先覆蓋 26 個 `class=value` key；config＝seed，
  owner＝唯一 runtime producer；task 控制範圍用 compile-time `controls[]`（唔放
  `tasks.json`）；pilot `log_debug_mode`／producer=`nclog`；0x1103 保留 wire 格式、
  shadow→warning→enforce；要跨 OTA 保留的值放 NCSTORE／config，`state.ncst` 保持派生
  cache；cache dictionary owner 完全分開。
- **仍要你決定**：§6 的 producer mapping（LED／I80／SPI／frame_ms；last mode／
  current／on_end；pixel brightness；credentials）、0x1103 兼容期限、persistence 權威、
  pilot 次序、task 定 module 做 producer、legacy NVS 去留。

---

## 0. 一句話

**Per-leaf（逐個 scalar parameter）一個 producer；所有人可讀 status；非 producer
只可以送 request；producer 由 compile-time manifest 宣告、task init 時 claim。**
先加 read／manifest／claim／shadow（唔改行為），再 pilot 一個 key 強制，最後逐個
domain 擴展。唔好一次過搬 286 個 schema key 或者改 NCSTATE format。

---

## 1. 現況（唯讀審計，2026-12-15）

### 1.1 今日唔止一個「state manager」

| 層 | 角色 | 主要 API／檔案 |
|---|---|---|
| Legacy `nc_state.c` | 12 格 NVS／FILE 小狀態（log、brightness、OSD、theme） | `nc_state.h`；writer enum 只記錄、唔拒絕 |
| **NCSTATE** | schema-driven RAM value store＋`state.ncst` 派生快取；286 個 schema key，其中 **26 個 `class=value`** 入 store，260 個 `struct` 由 cfg／driver 直接讀 | `sys/state/nc_state_api.[ch]`、`nc_state_boot.c`、`nc_state_store.[ch]`、`nc_state_schema*` |
| **NCSTORE** | 權威用家 DB（WiFi 憑證、last mode 等） | `nc_state_db.[ch]`、`nc_cred.[ch]` |
| `nc_cfg` | `/config/*.json` → typed cfg structs；最多 consumer 嘅實際讀取來源 | `sys/config/nc_cfg*` |
| `cache_tbl`／`cache_dict` | 7 個 cache slot 狀態＋NCDICT cache key 索引 | `sys/cache/*` |

### 1.2 「所有成員可經 state manager 讀 status」今日未成立

- 只有 6 個 production component 有 `state` 依賴：`file_action`、`nclog`、
  `render_task`、`lvgl_task`、`pixel_paint_task`、`main`；`mode`、`pixel_effect_task`、
  `task_manager`、`schedule`、`bus_net`、`hw_action` 等連 header/include 都未有。
- Production `nc_state_get_*` 只有 `main.c` 一個 caller（status 顯示 frame_ms）；
  `nc_state_bind_*`、`nc_state_dyn_*` 冇 production caller。
- 只有 26 個 value key 入 NCSTATE；260 個 struct 由 cfg／各層直接消費。
- Read API 只回 value＋bool；**冇** per-key state／source／producer／version／flags。
- Legacy `nc_state` 嘅 writer enum 明文「只做記錄」（`nc_state.c`）。

### 1.3 寫入今日冇 producer 閘（已知多 writer／重複真相）

- **0x1103 `state` 分支**可以寫任何 schema key（唔檢查 `class`／producer／caller）；
  之後 `on_reboot` 會將所有 dirty key 寫入 `state.ncst`。
- `frame_interval_ms`／`cID`／`log_debug_mode`：config JSON、NCSTATE override、0x1103、
  identity／log 各有一份真相；driver 讀 cfg，status 讀 state，可以唔一致。
- WiFi 憑證：0x1103、`network.json` seed、`mark_good` 多條路徑；NCSTORE 同
  `network.json` 都可以持有 SSID／密碼。
- last mode：UI 直接 `nc_db_put_u32`；paint／UI 讀；mode／content 又各有 current mode。
- `on_end`：`pixel/registry.json` 同 `ui/ui.json` 兩份持久來源；0xF087 只改 RAM。
- `pixel.brightness`：只在 lvgl static＋直接 engine gain；冇 state key、唔持久。
- mode catalog：local scan／remote 兩路 LWW；冇 lock。
- Persist 語義：`persist` 只係 queue flag；`on_reboot` 只要 `dirty_count>0` 就寫全個
  store（非 persist set 都落盤）；per-key persist 未支援。

### 1.4 現有 owner／claim 概念唔係 state producer

`nc_cache_tbl_owner_t`／`nc_cache_dict_entry_t.owner` 係 **cache artifact owner**；
`nc_task` claims／provides 係接線 id；`nc_hw` owner／command／snapshot／claim 係
**硬體資源 owner**（好先例，但唔係 state）；`nc_action` command owner 係 dispatch。
Legacy `nc_state_writer_t` 只記錄。**State value 的 producer／控制範圍今日完全未存在。**

---

## 2. 設計原則（建議）

1. **Per-leaf producer**：每個 scalar parameter 一個 producer；collection／file／
   derived cache 用「單一 storage owner＋source」，derived transform 唔算 producer。
2. **Read 對所有人；write 只限 producer**；非 producer（0x1103 handler、UI、WebMaster、
   schedule）送 **request**，由 producer 決定收／拒／排隊／persist。
3. **分清五種角色**：Producer（唯一可寫 live value／override）／Importer、Seed
   （boot 由 config／default 匯入）／Requester（送請求）／Derived view（RAM 衍生，
   唔持久）／Cache、DB（各自 owner 管）。
4. **`state.ncst` 繼續係派生快取（＋可選 override）**；權威用家資料留 config／
   NCSTORE；runtime 值唔好寫返 JSON，亦唔好令 `state.ncst` 做權威 DB。
5. **Cache dictionary owner 完全分開**：唔重用 `nc_cache_tbl_owner_t`／
   `nc_cache_dict_entry_t.owner`；唔加 NCDICT entry；唔改 7 個 cache slots。

---

## 3. 提案

### 3.1 Ownership manifest：擴充 `schema/state-keys.json`

先只覆蓋 26 個 `class=value` key；260 個 `class=struct` 預設 `write=config`（只可
boot import／JSON 改），唔好一次過塞入 NCSTATE store。

```jsonc
{
  "producers": [
    { "id": "config",   "desc": "user config JSON (boot import only)" },
    { "id": "boot",     "desc": "boot/state internal" },
    { "id": "identity", "desc": "main identity (cID)" },
    { "id": "nclog",    "desc": "log subsystem" },
    { "id": "render",   "task": "render_task" },
    { "id": "lvgl",     "task": "lvgl_task" },
    { "id": "content",  "task": "render_task" },   // mode manager（2026-12-16 由 pixel_effect_task 搬入）
    { "id": "mode",     "component": "sys/mode" },
    { "id": "cred",     "component": "state/nc_cred" }
  ],
  "keys": [
    { "id": "0x00000002", "name": "NC_KEY_SYS_FRAME_MS",
      "unit": "sys", "type": "u16", "min": 1, "max": 1000,
      "path": "system.json:frame_interval_ms", "class": "value",
      "producer": "render", "write": "producer",
      "persist": "producer", "apply": "reboot" },

    { "id": "0x00000004", "name": "NC_KEY_SYS_LOG_DEBUG",
      "unit": "sys", "type": "u8", "min": 0, "max": 1,
      "path": "system.json:log_debug_mode", "class": "value",
      "producer": "nclog", "write": "producer",
      "persist": "producer", "apply": "live" },

    { "id": "0x00070002", "name": "NC_KEY_I80_WR",
      "unit": "i80", "type": "i8", "min": -1, "max": 54,
      "path": "hardware.json:I80.list[0].wr", "class": "value",
      "producer": "config", "write": "config" }
  ]
}
```

- `write="config"`：只可以 boot import；runtime request → READONLY；config JSON 係
  唯一 producer。
- `write="producer"`：config 做 seed；producer 可 runtime set／override；status
  `source` 顯示 config／cache／runtime。
- `producer`：每個 value key 必填、唯一；`write=producer` 時 producer 唔可以係 config。
- `persist`：`none`／`producer`／`config`；`apply`：`live`／`reboot`／`boot`（`reboot`
  等於今日「override 下次 boot 生效」行為，reply 要明示 pending）。
- `tools/gen_state_keys.py` 驗證＋生成 `nc_state_producers.[ch]`（或 keydef 加欄位）；
  `--check`／`state_budget`／`state_dump` 同步。**唔另開第二份手寫 owner 名單。**

### 3.2 Task 宣告控制範圍

- **放 `nc_task_t`／task declaration（compile-time）**，唔放 `tasks.json`；
  `tasks.json` 係用家 config，唔可以做 capability authority。
- Task 宣告 `controls[]`（producer id）；實際「可控制 range」＝ schema 中
  `producer == 該 producer` 嘅全部 keys（由 generator 計，唔手寫 range）。
- Task manager 在 `declare_all`／`attach` claim、`on_stop` release；`status tasks`
  顯示 controls；duplicate claim／跨 task 重疊 → boot log error＋拒絕。
- 例子：`render_task`→`render`（output loops）；`render_task` 的 mode manager→`content`；
  `lvgl_task`→`lvgl`；`pixel_effect_task` 不再有 content；
  `nclog`→`nclog`；`mode` module init→`mode`；`cred`→`cred`；`main`→`identity`。
- `.nct`／`.nce` 將來：第一 slice 唔好俾 plugin claim 固定 producer；dynamic
  `0xF0` keys 另設計 claim／allowlist（現時 WAMR 未接、test-only）。

### 3.3 Read API／status（所有人）

```c
typedef enum { NC_STATE_VAL_UNKNOWN=0, NC_STATE_VAL_DEFAULT,
               NC_STATE_VAL_VALID, NC_STATE_VAL_NOT_ACTIVE } nc_state_val_t;
typedef enum { NC_STATE_SRC_NONE=0, NC_STATE_SRC_DEFAULT, NC_STATE_SRC_CONFIG,
               NC_STATE_SRC_CACHE, NC_STATE_SRC_RUNTIME,
               NC_STATE_SRC_FW_FILL } nc_state_src_t;

typedef struct {
    uint32_t key;
    uint8_t  type;
    uint8_t  state;      // nc_state_val_t
    uint8_t  source;     // nc_state_src_t
    uint8_t  producer;   // generated nc_state_producer_t
    uint8_t  flags;      // override／dirty／persist_req／stale
    uint16_t version;    // runtime per-key，boot reset；唔持久
    union { uint32_t u; int32_t i; bool b; } value;
} nc_state_value_t;

bool nc_state_read(uint32_t key, nc_state_value_t *out);  // 所有人可 call
```

- 保留 typed `nc_state_get_*`／`bind_*`（改為 call 新 API），熱路徑唔受影響。
- Store 12 B 結構可以把 `_pad[3]` 用嚟放 flags／version（仍然 12 B，zero RAM
  overhead）；blob 格式唔變。
- `stale` 只誠實用於「config 檔少了保留快取」等情況；**唔好**把 cache_tbl STALE
  混入 state status。
- 「所有成員」落地：把 `state` 加入 runtime components／tasks 嘅 public dependency，
  或加一個薄 read-only facade；現有 6 個以外嘅 module（mode、content、schedule、
  task_manager、bus_net、hw_action）要逐步可由新 API 讀 status。
- 新增 `status state`（獨立於 `status cache`）：schema ver／crc／keys／values、
  dirty／persist_pending／denied／legacy_writes、producers claims、value 清單
  （key／value／state／source／producer／version／flags）；大量時拆 summary＋
  `state_keys` 或 query。`state_budget.py`／`state_dump.py` 同時修正 26 B→30 B
  header drift 同舊 key 數字。

### 3.4 Write／request API（producer-only）

```c
// nc_state_producer.h — 只有 state 內部、owner module、task_manager 用
typedef struct {
    esp_err_t (*request)(uint32_t key, const nc_state_value_t *want, uint8_t flags);
} nc_state_producer_ops_t;

bool nc_state_producer_claim(nc_state_producer_t producer, const char *claimant,
                             const nc_state_producer_ops_t *ops);
void nc_state_producer_release(nc_state_producer_t producer, const char *claimant);

nc_state_set_res_t nc_state_producer_set(nc_state_producer_t producer, uint32_t key,
                                         const nc_state_value_t *v, uint8_t flags);

// 所有人可用；驗 producer／write policy／claim，再 call owner request callback
nc_state_req_res_t nc_state_request(uint32_t key, const nc_state_value_t *want,
                                    uint8_t flags);
```

- `nc_state_set_res_t` 加 `NOT_PRODUCER`／`READONLY`／`PRODUCER_ABSENT`／
  `CLAIM_CONFLICT`；未 claim → `PRODUCER_ABSENT`；第二個 claim → fail＋log E。
- **Identity**：compile-time producer id＋init-time claim（唔需要 per-key
  registration／opaque handle；C 唔係 security boundary，handle 只係多 plumbing）。
  Claim 以 producer 為單位；per-key policy 由 manifest 決定。
- **Shadow first**：`enforce=0` 時 legacy direct set 仍可寫但計 `legacy_writes`／
  log；pilot 才對指定 key／domain 回 `NOT_PRODUCER`／`READONLY`。唔好一次過對所有
  0x1103 硬 reject。
- **Persist**：第一 slice 唔好假裝 per-key persist；現時 persist 寫全 store，要修
  `on_reboot` 只按 `PERSIST_REQ`／owner 要求 persist；per-key persist 另評估
  NCSTATE v3 flag 或 NCSTORE。
- **Lock**：state／mode／NCSTORE 現時冇 mutex；producer request mailbox 可以序列化
  owner 寫入，但 module 本身要單一 context 或加鎖；decoder 兩個 context 並行寫
  同一個值嘅問題要一齊修。

### 3.5 Config／override／CID／merge／cache 邊界

| 機制 | 建議 |
|---|---|
| Config JSON（L1） | `write=config` key 的唯一 producer；`write=producer` key 的 importer／seed（`source=config`） |
| State override（L2） | 只有 declared producer 可寫；有效期＝config 值集未變（`src_hash`）；config 值變 → rebuild，override 清走（現有行為） |
| cID | producer=`identity`；`fw_fill` 係唯一合法例外；identity 可寫 config＋state mirror；其他人唯讀 |
| Core merge | Derived RAM view，唔算 producer、唔持久；維持 B03／state override 之後做 |
| `cfg.ncst` | 保持 parse 完、state／merge／CID 之前嘅 base snapshot；ownership 改動唔可以污染 |
| NCSTORE | 權威用家資料；唔受 config 改／cache 清除影響；producer=domain owner |
| derived caches | 唔算 parameter；由 cache owner 管；唔好同 producer ownership 綁 |

### 3.6 Command／UI／WebMaster／schedule

- **0x1103**：wire 格式保留；`state` 分支改 `nc_state_request()`；`log_debug`→
  `nc_log_request()`；`wifi.cred`→`nc_cred_request()`；`fs_format`→
  `nc_boot_request_format()`；`file_mode`→ store request。唔好再直接 call
  `nc_state_set_*`／`nc_cred_*`／`nc_log_set_levels`。
- **UI**：mode 用 `nc_content_request_mode()`（已有）；last mode 由 content owner
  apply 成功後寫，UI 唔好直接 `nc_db_put_u32`；UIPrefs owner=lvgl（UI 本身係 owner
  task，可 owner set），brightness 硬體 owner 若係 render 就經 request／現有 handoff。
- **WebMaster**：firmware HTTP 只係 static GET/HEAD，冇 write API；所有寫入其實係
  NC4 commands＋host-side cache API。Command 改 request 後 WebMaster 自動一致；
  firmware 唔需要新 write API。讀取用 `status state`；`/api/cache` 保持 cache 語義。
- **Schedule**：繼續 push 幀入 `nctx`；佢係 requester／command source，唔係 producer；
  改 schedule 內容用檔案／upload；first-boot template 係 seed exception。
- **檔案 upload／USB MSC**：user source；firmware 只做 seed／fw_fill（cID、缺 task、
  schedule 範本）；runtime owner override 唔好寫返 JSON。
- **`nc_hw` 先例**：owner task 唯一 writer＋command queue＋snapshot＋claim；state
  producer／request 照同一 pattern。

### 3.7 Domain mapping（初稿，需用家確認）

| Domain／參數 | 建議 producer／write | 備註 |
|---|---|---|
| `sys.frame_interval_ms`／`num_pixels` | `render`／producer（apply=reboot 或 live） | `apply=reboot` 時 owner 接受 override 等下次 boot，回覆要明示 pending |
| `sys.log_debug_mode` | `nclog`／producer（live） | 修重複真相；NVS 只做 owner early-boot cache |
| `sys.cID` | `identity`／producer（persist=config） | 唯一 fw_fill 例外 |
| `i80.*`／`led.*` | `render`／producer（apply=reboot）或 `config` | 要唔要保留 runtime override 由用家決定 |
| `spi.*`／RMT／未 typed | `config`／config | 先唔擴大；RMT class/apply 要清 |
| `tasks.json` level/aff/prio | `config`／config | task_manager 只補缺；冇 runtime producer |
| mode catalog | `mode`／producer（source=local/remote） | `mode` 唯一 storage writer；content local scan 改 request；要加 lock／mailbox |
| last mode（NCSTORE） | `content`（或 `mode`）／producer | UI／0x3105 只 request；apply 成功才寫 |
| current mode／on_end | `content`／producer | 兩份 on_end 檔要選一個 canonical（建議 registry.json；UI preview 讀 content）；0xF087 requester |
| WiFi credentials | `cred`（或 `net`）／producer | 只有 `nc_cred` 內部寫；外部 request；`network.json` seed 係 importer |
| UI prefs（disp.bright/osd/theme） | `lvgl`／producer（live） | 已係實際唯一 writer；補 claim／status；render 套 PWM 係 handoff |
| `pixel.brightness` | `render`（或 `content`）／producer | 新增 key；UI／0x3105 request；persist 待定 |
| schedule | file=config/user；cache=`sched` | schedule 唔係 state producer；係 command requester |
| boot flags／`master_cid` | `boot`／`identity` | 要唔要納入 ownership 表待定；至少 read status |

---

## 4. 分階段 Roadmap

### Phase 0：決策（唔改 code）
確認 producer 詞彙、範圍（只 26 個 value key 定所有 domain）、`write=config` vs
`producer` 分類、pilot key、0x1103 兼容、persist 政策。

### Phase 1：Read-all＋ownership table＋claims＋shadow（最小第一 slice）
1. `schema/state-keys.json` 加 `producers[]`＋`producer`／`write`／`persist`／`apply`；
   先填 26 個 value key；struct 預設 config。
2. `tools/gen_state_keys.py`：驗 producer、生成 C 表；`--check`；`state_budget.py` 更新。
3. `nc_state_api`：`nc_state_read()`；store padding 放 flags／version（12 B 不變）。
4. `nc_state_producer.[ch]`：claim／producer_set／request；shadow audit counters；
   legacy setter 保留但計 `legacy_writes`。
5. `nc_task.h`＋task manager：`controls[]`；claim／audit；`status tasks` 顯示。
6. `main.c`：`status state`；boot log claims／conflicts／unclaimed。
7. 全 runtime component read 依賴（`state` public 或 read facade）。
8. Tests：`stateSchema_test`、`stateStore_test`、新 `stateProducer_test`、task controls
   test；`run_all.sh`＋`policy.json`；`state_budget`／`state_dump` 修。

**Exit**：現有 host 全綠＋新測試；schema／budget check 綠；所有 value key 有唯一
producer；**行為同今日一樣**。

### Phase 2：強制 pilot（一個 key／domain）
- 建議先 pilot **`NC_KEY_SYS_LOG_DEBUG`，producer=`nclog`**：單一 key、已有
  dedicated handler、有重複真相；nclog 成為唯一 writer（NCSTATE＋ring＋NVS early
  cache）；0x1103 改 request；非 producer 拒；status 顯示 producer／source。
- 若優先修 NCSTORE 多 writer，可 pilot **mode／last_mode**：UI 唔再直接
  `nc_db_put_u32`；content（或 mode）owner 在 apply 成功寫；UI／0x3105 request；
  `on_end` 單一 canonical source。

### Phase 3：其餘 NCSTATE value key
逐 unit 決定 write：`led/i80/frame_ms/num_pixels` → `render`（reboot）或 config；
`cID`→identity；`spi`／RMT／未 typed→config。0x1103 state 分支全改 request；legacy
setter 移 private／只 tests；修 on_reboot persist 條件。

### Phase 4：非 state domains（如有需要）
NCSTORE last mode／credentials；mode catalog；UI prefs／pixel brightness／on_end；
可選 `schema/control-owners.json` 或統一 read facade；**唔好**塞入 `keys.ncst`。

### Phase 5：清理
Legacy `nc_state.c` 改名／文件化或收斂；修 state_dump／state_budget header；
更新 docs；移除 dead／double source。

---

## 5. 明確唔好做住／界線

- ❌ 一次過搬 286 key／260 struct 入 store／ownership；改 NCSTATE format（除 padding
  flags）。
- ❌ 改 `keys.ncst`／`nc_cache_dict_entry_t`／7 個 cache slots／cache owner enum；
  把 cache STALE 當 value status。
- ❌ 把 `tasks.json` 做 capability manifest；俾 NC4 peer／plugin／schedule 直接拿
  producer identity。
- ❌ Runtime 值寫返 config JSON；令 `state.ncst` 做權威 user DB。
- ❌ 立即對所有 0x1103 硬 reject；先 shadow＋pilot。
- ❌ 把 `nc_hw` owner／`nc_task` claims／cache owner 當現成 state producer。
- ❌ 未決定 `on_end` canonical／`effects.json`／pixel brightness owner 就硬改。

---

## 6. 待用家拍板（最關鍵）

1. **範圍**：所有成員可讀 status 係 (a) NCSTATE 26 個 value key，定 (b) 所有 domain
   parameters？(b) 要 parameter registry／read facade。
2. **Single-producer 定義**：每 key (a) config-only、(b) producer override（config
   seed）、定 (c) 並存以 source 區分？邊個 key 屬邊類（尤其 LED／I80／SPI／frame_ms）。
3. **Producer mapping**：LED/I80/SPI 歸 `render` 定 `config/hw`？last_mode／
   current／on_end 歸 `content` 定 `mode`？`pixel.brightness` 歸 `render` 定
   `content`？credentials 歸 `cred` 定 `net`？
4. **0x1103 兼容**：舊 host 對 LED／frame_ms／log 的 state override 要唔要保留？
   Enforce 時回 `ok=0` 定 warning＋legacy？
5. **Persistence 權威**：runtime override 要唔要跨 cache 清除／OTA 保留？要就放
   NCSTORE／config；`state.ncst` override 被清可接受？
6. **Pilot**：先 `log_debug_mode`（NCSTATE）定 `mode/last_mode`（NCSTORE）？
7. **Read status 欄位**：要唔要 per-key version／stale？source 跨 reboot
   provenance（要 v3）定 best-effort＋state_dump 對 JSON？status 全列定 summary＋
   單 key query？
8. **Task／module 邊界**：producer 一定係 task，定可以係 module（mode／nclog／
   cred）？`controls` 要唔要支援多 producer／key range 字串？
9. **Plugin／dynamic keys**：`.nct`／`.nce` 將來 claim 0xF0 keys？現在完全排除
   （建議是）？manifest 要唔要擴展 controls？
10. **Legacy `nc_state.c`**（NVS）要唔要納入 producer 表？boot flags／log／UI prefs
    歸邊個 owner？
11. **UI／WebMaster**：接受所有寫入經 owner request？要唔要新 producer status 頁／
    ACK 回 owner／pending？

---

## 7. 主要證據速查

- NCSTATE 26 value keys／260 struct：`firmware/components/sys/state/include/nc_state_schema_data.h`；
  `nc_state_boot.c` build_records；`schema/state-keys.json`。
- Runtime set 唯一 production caller：`nc_status_action.c` 0x1103 state handler（2026-12-30 由 file_action 搬入）。
- Production read caller 只有 main：`main.c` status frame_ms。
- State 依賴（6 個 production components）：各 component `CMakeLists.txt`。
- 重複真相：`nc_status_action.c`（log_debug、wifi.cred，原住 file_action）、`nc_log.c`、`nc_ui_spec.c`
  （last mode）、`nc_ui_registry.c`／`nc_px_content.c`（on_end）、`main.c`
  （on_reboot persist、cID）。
- 現有 owner 概念：`nc_cache_tbl.h`／`nc_cache_dict.c`、`nc_task.c`、`nc_hw.h`、
  `nc_action.c`、`nc_state.h`／`nc_state.c`。
- Tool drift：`tools/state_dump.py`／`tools/state_budget.py` header 26 B，但
  `nc_state_blob.h` ver 2 header 係 30 B。
- Cache 邊界：`cache-dictionary.md` §2；`cache-files.md` §0.2；`nc_cache_dict.c`。
