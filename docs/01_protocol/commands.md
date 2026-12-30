# 指令使用現況與新增規則

> **用途**：回答兩個問題 ——「現在實作了哪些指令」與「要加新指令時該放哪裡」。
> **原則**：**能重用就不新增。** 舊專案的 `slave/schema/*.json` 是權威表，先查再決定。
> 相關：`slave/schema/*.json`（mp_Net-Core）、`transports.md`

---

## 1. 新指令的四條規則

1. **先查舊 schema**：`sys` / `status` / `file` / `ota` / `pixel` / `stream` / `bench` / `hw` / `now` / `heartbeat` / `audio`。
   有現成的就直接用，欄位也照它的順序與型別。
2. **真的沒有才加**，而且加在**語義所屬的域的最後一個空號**，不要另開新域。
3. **測試專用一律放 `0xFxxx`**，不得混進產品域。測試指令可以隨時刪，不影響對外契約。
   **`0xFxxx` 整個區段都是「假指令」**：它們不是產品功能，是量測與回歸用的工具。
   上游 `mp_Net-Core` 的 schema **沒有這個區段** —— 看到 `0xF0xx` 就當它不存在（見 §3）。
4. **handler 住在所屬域**：產品域放 `components/action/<域>_action/`；測試／量測
   指令因鐵律 11（`firmware/` 只放產品）住 `modules/lab/components/test_action/`，
   只喺 `--tests` build 加入（**名字 `test_` 開頭就係測試**）；`main.c` 只做裝配
   （建 decoder → 呼叫各 action 表），唔應該再有新 handler。2026-12-30 起所有
   產品域（file／hw／ota／pixel／sys／status）都住 `components/action/`；`main.c`
   只餘 PXBENCH（0xF062，測試映像用）一個 handler。

   **目錄名 = 上游 schema 的 group 名**：

```text
components/action/
├─ file_action/     0x20xx  file 域（FILE_*）                                    ✅
├─ hw_action/       0x14xx  hw 域（HW_CTL / HW_QUERY；0x1409 由 handler 發）  ✅
├─ ota_action/      0x22xx  ota 域                                            ✅
├─ pixel_action/    0x31xx  pixel 模式域（pixel.json 8 條）                    ✅ 2026-12-30
├─ sys_action/      0x10xx  sys 域（6 條；discovery 靜態／FF 節流一齊住度）    ✅ 2026-12-30
├─ status_action/   0x11xx  status 域（STATUS_GET／STATUS_SET／ROUTE_GET）      ✅ 2026-12-30
├─ bench_action/    0x18xx  bench 域                                          ⬜ release 未註冊（--tests 時喺 modules/lab test_action）
└─ test_action/     0xFxxx  測試／量測區（test_* = 測試；--tests 先編）       ✅ 實際住 modules/lab/components/test_action/
```

> 2026-12-30 實況：`components/action/` 的產品域 component 有 file／hw／ota／pixel／
> sys／status；`bench` 仍未搬入（只喺 `--tests` 嘅 lab test_action）。`test_action`
> 因鐵律 11（firmware 只放產品）住 `modules/lab/components/test_action/`，只喺
> `--tests` build 加入。`main.c` 已冇產品 handler，只剩 PXBENCH（0xF062，見 §3）。

### 1.1 指令 ID 分區（含外掛保留區）

| 區段 | 用途 | 實作位置 |
|---|---|---|
| `0x1000–0x10FF` | sys 域（REBOOT／SET_MASTER／SYS_TASK_*／discovery） | `action/sys_action`（2026-12-30 由 main.c 搬入） |
| `0x1100–0x11FF` | status／config／route 域 | `action/status_action`（2026-12-30；STATUS_SET 原住 file_action，0x1104 只係回覆號） |
| `0x1400–0x14FF` | hw 域（HW_CTL／HW_QUERY） | `action/hw_action`（2026-12-06 舊 hw_actions 遷移） |
| `0x1800–0x18FF` | bench 域 | release 未註冊；`--tests` 時喺 `modules/lab/components/test_action` |
| `0x2000–0x20FF` | file 域 | `action/file_action` |
| `0x2200–0x22FF` | OTA 域 | `action/ota_action` |
| **`0x3000–0x33FF`** | **核心功能域**（跟舊專案編號）：`0x30` stream／`0x31` pixel／`0x32` audio／**`0x33` motor（新增）** | `0x31` → `action/pixel_action`（見 §1.1.3）；`0x33` 見 §1.1.2；`0x30/0x32` 未做 |
| **`0x3400–0x3FFF`** | **外掛私有指令（保留）**：模組喺 `build.json` 的 `cmds` 宣告，由 ncm 註冊／路由；核心區唔可以由外掛佔用 | `components/sys/ncm`（路由，未實作） |
| `0xF000–0xF0FF` | 測試／量測（唔係產品功能） | `modules/lab/components/test_action`＋相關 bench；release 仍殘留歷史 0xF0xx（見 §3「release 仍會註冊嘅 0xF0xx」） |

### 1.1.1 指令表由 component 自己登記（2026-11-19）

以前 `main.c` 有一張寫死的清單（`tables[] = { &s_core_action_table, … }`）——
「邊條指令入映像」由 `main.c` 決定。現在改成**自己現身**：

- 每個 component 用 `NC_ACTION_TABLE_DEF(...)` 宣告表；巨集會產生一個
  **constructor**，在 `app_main` 之前呼叫 `nc_action_add()` 把表交去管理器。
- `main.c` 只叫 `nc_action_init_all()`，**冇清單、冇 `#ifdef` 列表**。
- 登記表**冇固定上限**：先收在 8 格靜態表，滿了 `malloc` 更大再搬（constructor 在 heap 初始化之後跑）。
- 代價：component 冇任何 symbol 被 main 引用 → 要加 `WHOLE_ARCHIVE`
  （`file_action`／`ota_action`／`test_action` 已加），否則 linker 會整份丟掉。
- 效果：**「呢個 component 有冇 link 進來」就是唯一開關** —— 加／減一個 action
  資料夾就加／減一組指令，`main.c` 唔使改。實測（2026-11-19，S3 測試映像）：
  改前改後 `status cmds` 都是 **85 條（其中 0xF0xx 58 條）**。

> 對照舊專案 `mp_Net-Core/slave/action/registry.py`：那邊是「每個 module 自己
> `register(app)`，`app.py` 只叫 `register_all(app)`」。C 版把 registry 也拿走，
> 由 linker／constructor 做，所以連 registry 清單都唔需要。

### 1.1.1b `0x14xx` hw 域（舊 hw_actions 遷移，2026-12-06）

舊專案 `mp_Net-Core/slave/schema/hw.json` 嘅 HW_CTL／HW_QUERY 直接搬過嚟；**冇新指令 ID**。
實作：`firmware/components/action/hw_action/`；wire 解析 host test 16/16。

| CMD | 名稱 | Payload | 行為 |
|---|---|---|---|
| `0x1401` | HW_CTL | `type u8` `id u8` `label str_u16len` `value u16` | 單向（唔回覆；廣播都執行） |
| `0x1402` | HW_QUERY | `type u8` `id u8` | 回 `0x1409` |
| `0x1409` | HW_QUERY_RSP | `ok u8` `type u8` `id u8` `json str_u16len` |  |

`type`（同舊 `hw_manager.py`）：`0`=PIN、`1`=PWM、`3`=I2C、`8`=VBTN、`0xFE`=encoder event。

- **enc_delta**：`type=0xFE`（或 `label="enc_delta"`），`value` 係 **u16 signed**（`0xFFFF`=-1）。
  例 +9：payload hex `FE 00 09 00 "enc_delta" 09 00`。
- **VBTN**：`id=0` → back（舊 `btn`）、`id=1` → confirm（舊 `encC`）；`value=0` = 按下（active-low），
  只喺 1→0 邊沿注入一次。例 confirm 按下／放開：`08 01 04 00 "vbtn" 00 00`／`... 01 00`。
- **PIN**：`label="btn"/"back"` → back；`label="encC"/"confirm"` → confirm；
  其他 label → `hw_action` 喺 decoder task 直接 `gpio_config`／`gpio_set_level`
  （唔使 task queue；照樣檢查保留腳位／claim）。`hw_gpio` owner 已於 2026-12-18 退役。
- **PWM**：`nc_pwm_drv_set(id, value)`（未 install 就 log）。
- **I2C（2026-12-22）**：`0x1402 type=3 id=N` → scan bus N，回 `0x1409` json `{"bus":N,"addrs":["0x6A",...]}`；未 install → `{"err":"no_i2c"}`。SPEED_SET 0x1403–0x1408 未遷移（speed 由 config 決定）。

注入經 `nc_enc_drv_inject_delta/confirm/back()` 入返 `drv_enc` 同一組 counters；UI 分唔到
真硬件定命令注入（`status display.input.virt` 有帳面）。`0x1401` 廣播政策係 `EXEC_SILENT`
（跟舊專案單向行為）。

### 1.1.2 `0x33xx` 電機域（Motor，新增 2026-11-22）

跟 `0x30` stream／`0x31` pixel／`0x32` audio 同一個風格：**`0x33xx` = 電機**。
呢個係**核心域**，唔係外掛私有區；由我方定義，對方（棕樹叔叔的 UART 裝置）照住實作。

**設計原則：目標 ＋ 時間（set-and-follow）** —— 匯流排上只有「意圖」，波形喺本地產生。
一次移動一幀（`9 + payload + 4`），移動完線上是 0；唔可以逐格／逐角度餵。

| CMD | 名稱 | 方向 | Payload | 說明 |
|---|---|---|---|---|
| `0x3301` | MOTOR_SET | M→S | `axis u8` `target u16` `ms u16` `flags u8` | 目標位置 ＋ 到位時間。`ms=0` = 用預設速度 |
| `0x3302` | MOTOR_STOP | M→S | `axis u8` `mode u8` | `0`=減速停、`1`=急停、`0xFF`=全部 |
| `0x3303` | MOTOR_QUERY | M→S | `axis u8` | 查即時狀態（回 `0x3304`） |
| `0x3304` | MOTOR_STATE | S→M | `axis u8` `pos u16` `target u16` `state u8` `ms_left u16` `flags u8` | `flags.bit0` = `pos` 係開環估算（唔好假裝準） |
| `0x3305` | MOTOR_HOME | M→S | `axis u8` `timeout_ms u16` | 找限位／回零（推桿上電用） |

**位置單位**：`0..4095`（`u16`，12-bit），跟舊專案 `slave/lib/hw/uart_motor.py` 一致 ——
`0` = 全收、`4095` = 全伸、`2048` = 半程。
Servo 由 LV2 映射成脈寬（`500 + pos × 2000/4095` µs、50 Hz）；工具層再顯示角度，**wire 上唔用度數**。

**`flags`（`0x3301`）**

| bit | 意思 |
|---|---|
| 0 | 相對位置（1）／絕對位置（0） |
| 1 | 到位主動回 `0x3304`（事件），唔使 poll |
| 2–7 | 保留，送 0 |

**落地分工**

| 角色 | 要做什麼 |
|---|---|
| 我方 LV2 | 收 `0x3301` → 自己內插（servo）或餵 `uart_motor.move_to()`（推桿）；到位／邊界 → 停 |
| 棕樹叔叔的 UART 裝置 | 最少實作 `0x3301`／`0x3302`；有 `0x3303/04` 更好（面板顯示得到位置） |
| 若他晶片跑不動 NC4 | 由我方 LV2 翻譯成他的私有 frame（`FF addr value FE` 之類），他一行都唔使改 |

**同其他域的邊界**

- `0x3105 MODE_SET`（`mode_type=2` SERVO 組）＝ 播一段**編排**；`0x3301` ＝ **直接定位**。
  關係同 LED 一樣：`0x3105`（模式）對 `0x3003`（逐幀直推）。
- `0x1401 HW_CTL`（PIN／PWM）＝ 手動佔空比，用來測試／逃生，**唔好做正式電機接口**（冇時間、冇限位、冇回授）。

> 現況：新韌體未實作 `0x33xx`（收到只會 `ESP_LOGD 未註冊的 cmd`）；舊專案 `schema/` 亦未有 `motor.json`。
> 兩邊都未落地之前，對外只可以講「號碼已分配、定義已定」，唔可以講「已經通」。

### 1.1.3 `0x31xx` pixel 模式域（mp `slave/schema/pixel.json`；2026-11-30 對照）

mp_Net-Core 係權威：`slave/schema/pixel.json` 8 條 ＋ `doc/01_protocol/02_command_index.md`、
`04_pixel_protocol.md`。我們**冇新增任何 0x31xx 號碼**；以下係實作現況同偏差。

| CMD | mp schema | mp 參考實現（`pixel_actions.py`） | 我們 | 偏差／備註 |
|---|---|---|---|---|
| `0x3101` | ✅ | ✅ `on_mode_list_query` | ✅ `on_mode_list` | 我們只出 LED（type 0／1）；mp 容許 type 0=全部、2=SERVO、3=AUDIO。 |
| `0x3102` | ✅ | ✅ | ✅ | count 上限 **250**（mp 255）；entries 每筆 2 B u16（同 mp）。 |
| `0x3103` | ✅ | ⚠️ mp code 冇 handler（文件話有） | ✅（我們補） | **時間由步數推**（效果以步／視覺幀定義）：`elapsed_ms = steps_played × frame_interval_ms`、`total_ms = steps_total × frame_interval_ms`（0＝未知／不限）；2026-12-08 起，唔再用 wall clock、亦唔再固定 0。DEV（type 0）未實作（一律回 type 1）。 |
| `0x3104` | ✅ | ⚠️ 同上 | ✅ | `mode_id` 由所有「真正套用成功」路徑更新（開機／`0xF06F` reload／auto_play 換場／`0x3105`，2026-12-08 修好之前只有 `0x3105` 會更新）；`running` 要 `ready` 且非 fallback。`elapsed_ms` 是步數時間，不是板間時鐘錨點（舊講法已作廢）。 |
| `0x3105` | ✅ | ✅ `on_mode_set` | ✅ | **brightness 未支援**（mp：0–254、255=不改；我們只出 W）；type=0 我們接受（mp 講 Master 不可用 type 0）。MODE_SET 不回 ACK（同 mp）。**模式長度唔由指令設定**：長度由 mode 內容定義（`maxF`／效果 `end_Time`，單位＝步）；`start_delay_ms` 只係起播對齊時間（2026-12-08 用家定義）。 |
| `0x3106` | ✅ | ✅ `on_mode_stop` | ✅ | mp 文件：action 0=暫停（保留模式狀態）、1=全關閉；**單播回 `0x3104` 作 ACK、廣播不回**。我們照 action 做：**0＝暫停／凍結最後一格（保持畫面、唔熄燈、mode_id 保留）**、**1＝熄燈（fallback 黑、mode_id=0、steps 清 0）**；冇 ACK（mp code 亦冇送；文件／實作不一致）。 |
| `0x3107` | ✅ | ✅ `on_mode_detail_query` | ✅ | 由 `components/sys/mode` 目錄答；`0x3108` payload：`type,id,total_ms u32,name(str_u16len)`。**`total_ms = 目錄 steps × frame_interval_ms`**（2026-12-08；目錄由 local 掃描記低每 mode 一輪幾多步；remote 冇步數→0）。名上限 `NC_MODE_NAME_MAX`=32 B。 |
| `0x3108` | ✅ | ✅ | ✅ | 同上。 |

**共同規則（mp 04 §4）**：`MODE_SET`／`MODE_STOP` 支援廣播（ADDR 0／NC4 `0xFFFF`），
廣播時不回覆；`MODE_GET`／`MODE_LIST_QUERY`／`MODE_DETAIL_QUERY` 係指定單播、必回覆。
`mode_type`：0=系統（只出現在 `MODE_GET_RSP` 的 DEV／UNKNOWN）、1=LED、2=SERVO、3=AUDIO；
內部 id = `(mode_type << 8) | mode_id`，`MODE_LIST_RSP` 每筆 2 B LE。

> **實作位置（2026-12-30）**：8 條的產品 handler 全部住
> `firmware/components/action/pixel_action/nc_pixel_action.c`（table=`pixel`），沿用
> `sys/mode` 的模式目錄（NCMODES）同 `render_task` 的 mode manager（`nc_px_content`）。
> - `0x3101`／`0x3102`／`0x3107`／`0x3108` 永遠編入（冇 pixel 的控制面板都要答）；
> - `0x3103`／`0x3105`／`0x3106` 只在 render_task 有 build ＋ `CONFIG_NETCORE_CONTENT=y`
>   才編入（top-level CMake 經 `ENV{NC_RENDER_TASK_BUILT}` 傳條件）；
> - `0xF085`／`0xF086`（self-fetch／catalog reload，0xF0xx 測試域）留 `sys/mode/nc_mode_action.c`；
>   `0xF06D`／`0xF06F`／`0xF087` 留 `render_task/nc_px_content_action.c`。

> **結論**：冇「新指令」超出 mp；唯一「超出 mp 參考實現」係 `0x3103/0x3104`
> （schema 有、mp code 冇，我們補了；2026-12-08 起 `elapsed_ms/total_ms` 由
> **步數 × frame_interval_ms** 推，模式目錄／時間語義同 mp 對齊）。
> 其餘係**未達** mp 語義：brightness、MODE_STOP 的 action／ACK、DEV、list count 250。
> 我們自己的 `0xF0xx` 全部屬測試域，唔屬產品域（見 §1.1）。

### 1.2 `action` 到底是什麼：表格＋handler，唔係可載入檔案

- **表格**只係索引：`{cmd, handler, owner}`（`nc_action.h`），開機統計→一次配置→
  排序→封存；`nc_action_find()` 二分搜尋。
- **具體功能**係每個域自己寫的 C handler（`on_<動詞>`），住喺該域的 component。
- **唔會引入 `.nca` 副檔名**：`.nct`／`.nce` 係「可載入容器」（資料＋機器碼）；
  指令 handler 係固件程式碼，唔可以亦唔應該由外部載入（安全／實時／ABI）。
  如果將來要俾外掛加指令：指令 ID 寫入 `.nct` 的 manifest／`build.json`，
  由 ncm 受控路由（配額＋timeout），唔係新增檔案格式。

> **歷史（2026-11-04）**：8 條測試指令搬出 `main.c`（現住
> `modules/lab/components/test_action/`，`NC_ENABLE_TESTS` gate）。
> **2026-12-30 現況**：`main.c` 的 `s_core_actions[]` 已經刪除；原本 8 條產品指令
> 分拆到 `action/sys_action`（`0x1002`／`0x1005`／`0x100D`／`0x100E`／`0x100F`／
> `0x1016`）同 `action/status_action`（`0x1101`／`0x1105`，另 `0x1103` STATUS_SET
> 由 `file_action` 搬入；`0x1104` 只係回覆號，FILE_MKDIR 沿用）。discovery 嘅靜態
> 狀態／FF 節流一齊搬入 sys_action；main 只保留 `nc_sys_action_set_cid()`／
> `nc_sys_action_announce()` 兩個呼叫點，同經 `nc_status_info_get()` 交出 probe 快照。
> 所有產品域（file／hw／ota／pixel／sys／status）而家都住 `components/action/`。
>
> 之前我寫的 `core_action` 是錯的 —— 沒有這個 group。`0x1xxx` 在上游屬於 **`sys`**。



---

## 2. 目前已實作

| CMD | 名稱 | 來源 schema | 狀態 |
|---|---|---|---|
| `0x1002` | SLAVE_ANNOUNCE（開機廣播公告；payload 同 mp 有版本差，見 [`command-matrix.md`](command-matrix.md) §6） | sys.json | ✅ |
| `0x1005` | SYS_TASK_QUERY | sys.json | ✅ |
| `0x1006` | SYS_TASK_RSP | sys.json | ✅ |
| `0x100D` / `0x100E` | IDENTIFY_REQ / IDENTIFY_RSP（搜尋掃描；payload 同 mp 有版本差） | sys.json | ✅ |
| `0x100F` | REBOOT | sys.json | ✅ |
| `0x1016` | SET_MASTER | sys.json | 🟡 只寫 `master_cid`；缺 `master_mac`／`role`／`pair_claimed` 完整語義 |
| `0x1101` | STATUS_GET（keys：空 / `?` / sys,mem,task,modules,**provides**,storage,ncm[,net]） | status.json | ✅ |
| `0x1102` | STATUS_RSP（`status_json`） | status.json | ✅ |
| `0x1811`–`0x1814` | BENCH_READY／DATA／RESULT／REPORT | bench.json | ⚠️ 只喺 `--tests` 的 `modules/lab/components/test_action`：`0x1811`–`0x1813` handler，`0x1814` 由 `bench_report` 發；release 完全冇 |
| `0x2201`–`0x2220` | OTA 子集（BEGIN/WRITE/END/ABORT/ACK/VERSION/CAPS/PROGRESS/STATE/ERROR/APPLY） | ota.json | ✅ |
| `0x3101`–`0x3108` | pixel MODE_LIST／GET／SET／STOP／DETAIL（0x3102／0x3108 兼作 remote feed 接收） | pixel.json | ✅（2026-12-30 集中 `action/pixel_action`；0x3103／0x3105／0x3106 要 render_task） |
| `0x2001` | FILE_BEGIN（file_id/total/chunk/sha256/path → 開 `<path>.part`；成功回 `0x2004` offset=0） | file.json | ✅ |
| `0x2002` | FILE_CHUNK（file_id/offset/data；成功回 `0x2004`） | file.json | ✅ |
| `0x2003` | FILE_END（驗 sha → 舊檔 rename `.bak`、新檔上位 → 回 `0x2006`） | file.json | ✅ |
| `0x2004` | FILE_ACK（file_id + offset） | file.json | ✅ |
| `0x2005` | FILE_QUERY（path → 存在/sha256/size/free/pending） | file.json | ✅ |
| `0x2006` | FILE_QUERY_RSP | file.json | ✅ |
| `0x2007` | FILE_READ（path/offset/length → 回 `0x2002`，file_id=0） | file.json | ✅ |
| `0x2008` | FILE_CONFIRM（刪 `.bak`，清 pending） | file.json | ✅ |
| `0x2009` | FILE_DELETE（刪檔＋`.bak`＋`.part`） | file.json | ✅ |
| `0x200A` | FILE_UNDO（刪新檔，`.bak` 改回原名） | file.json | ✅ |
| `0x200B` | FILE_SCAN（target u8；0=local／1=SD；walk 後寫 **`/cache/manifest.ncst`（NCMANIF）**，冇回覆；正常情況**唔需要**叫，上傳／刪除會自動記錄） | file.json | ✅ |
| `0x2010` | FILE_ERROR_RSP（7 個 bool；`err_busy=1` = FAT 在 host 手上） | file.json | ✅ |
| `0x1103` | STATUS_SET（`System.file_mode`：0=交還 host、1=裝置接管；`System.fs_format`：1=下次開機抹 data 分區重建 FAT；`wifi.cred`：多組 WiFi 憑證，存 NCSTORE） | status.json | ✅ 子集 |
| `0x1104` | STATUS_ACK（`ok` + `message`） | status.json | ✅ |
| `0x1105` | ROUTE_GET（空 payload → 回開機時定下的路由表；**esp 擴充，唔喺 mp schema**） | — | ✅ |
| `0x1106` | ROUTE_RSP（`routes_json`；**esp 擴充**） | — | ✅ |

### `0x1105 ROUTE_GET`：為什麼要一條查詢指令

路由是**開機時**由 `system.json` 的 `routes[]` 讀進來、算一次就固定的（見
[../03_notes/routing.md](../03_notes/routing.md)）。它不隨時間變，但**改 config 之後
要能確認板子真的吃到了哪一份** —— 沒有這條指令就只可以看 UART 開機 log。

回覆長這樣（`nc4_router_json()` 產生）：

```json
{"set":1,"core0":3,"core1":1,
 "routes":[{"line":"nctx","core":0,"out":["decode0"]},
           {"line":"CDC","core":0,"out":["decode0"]},
           {"line":"UART","core":1,"out":["decode1"]},
           {"line":"TCP","core":0,"out":["decode0","UART"]}]}
```

- `set` = 1 表示表真的設過（0 = 冇人叫過 `nc4_router_set()`，router 等於冇開）。
- `core0` / `core1` = 各有幾條線派去第 0 / 第 1 核；`0` 代表該核的 decode 任務
  **不會被建立**（除非有 `nc4_router_keep()`）。
- `core` = 本地由哪一核解（`out` 裡第一個 `decodeN`）。
- `out` = **完整的目的地清單**（`decodeN` 與 link 名原樣照抄）：`decodeN` = 本地執行、
  link 名 = 轉寄。2026-11-08 起轉寄真的生效（見
  [routing.md §7.1](../03_notes/routing.md)）；只轉不解的行仍然唔會建立通道。

### `0x1103 STATUS_SET`：`System.fs_format` = 下次開機重建 FAT

沿用舊專案「設定狀態 → 下次開機生效」的做法，沒有新增指令號：

```json
0x1103 STATUS_SET  {"System":{"fs_format":1}}   persist=1
0x100F REBOOT
```

（也接受點分路徑 `{"System.fs_format":1}`，以及別名 `System.format`。）

- `fs_format=1` → 寫 NVS `boot/fs_format`，回 `0x1104 STATUS_ACK {ok,message}`；
  **不會在解碼路徑抹 7 MB**。`STATUS_SET` 只改狀態，格式化延後到開機。
- `0x100F REBOOT` → 下次 `storage_init()` 見到旗標：
  `nc_store_format()`（抹 7 MB → WL mount → `f_mkfs` → mount → seed）→ 清旗標。
- `fs_format=0` → 取消請求。
- 開機後 `STATUS_GET keys=storage`：
  - `req=1` = 有待處理的格式化請求（未 reboot）
  - `req=0` = 已消費
  - `fmt=0` = 這次開機真的重建過；`-99` = 沒走重建
- `first` 仍是「第一次初始化」旗標；`fs_format` 是**明確請求**，不受 `first` 限制。
- 風險：會清掉使用者所有檔案；只用在 factory reset 或 FAT 確定壞掉。
- 正常換韌體**不會**走這條：換版只刪 `config/*.json`，再 seed。

### `0x1103 STATUS_SET`：`wifi.cred` = 多組 WiFi 憑證（NCSTORE）

憑證唔用 NVS、唔用 NCSTATE：它是**用家資料**（cache 可以刪、憑證唔可以），
住 `/data/cache/store.ncst`（magic `NCSTORE`，見
[state-storage-format.md §13](../03_notes/state-storage-format.md)）。
一個檔案裝 10 組 SSID，**次序 = 嘗試次序**（最近連上的排最後）。

```json
0x1103 STATUS_SET  {"wifi":{"cred":{"add":{"ssid":"home","pw":"secret"}}}}
0x1103 STATUS_SET  {"wifi":{"cred":{"del":{"ssid":"home"}}}}
0x1103 STATUS_SET  {"wifi":{"cred":{"good":{"ssid":"home"}}}}   // 連線成功：排最後
0x1103 STATUS_SET  {"wifi":{"cred":{"clear":1}}}              // 連 .bak 一齊刪
0x1103 STATUS_SET  {"wifi":{"cred":{"list":1}}}               // 只讀
```

回 `0x1104 STATUS_ACK`，`message` 例如：

```text
cred add -> ok；n=2 last="home" ssids=["office","home"]
```

- **永遠唔會回密碼**（只回 ssid／count／last），log 亦一樣。
- `add` 同一個 ssid = 更新密碼並移去最後；滿 10 組丟最舊（同舊專案一致）。
- `pw` 可以省略（開網絡／開放式 AP）；`ssid` 上限 32 B、`pw` 64 B，超長明示失敗。
- 唔經 schema（key 空間 `0x0E……`），所以**冇編 WiFi 都寫得入、讀得到**；
  換 firmware 之後即刻用得着。
- 寫入係 atomic（`.tmp` → fsync → `.bak` → rename）；主檔壞會由 `.bak` 復原。
- `network.json` 的 `wifi.credentials[]` 只在 DB **完全空白**時做一次 seed，
  之後以 DB 為準（否則用家新加嘅 SSID 會被舊 JSON 蓋走）。

### `0x1101 STATUS_GET`：KEY 只是「揀邊幾份報告」，不是「查一個值」

> 常問：「不是輸入 KEY 就回覆嗎？為什麼會有 2.4 KB 那麼大？」

因為 KEY 揀的是**報告**，不是**欄位**。`sys` / `mem` / `tasks` / `provides` / `storage` / `ncm`
每一個都是一整份結構化報告，不是一個數字：

| KEY | 內容 | 大約大小 |
|---|---|---|
| `sys` | 版本、cID、晶片、運行時間、開機原因 | ~200 B |
| `mem` | 每個 class 的 plan 帳（宣告 / carve / 用量 / 峰值） | ~1,500 B |
| `tasks` | 每個任務 × 每個 loop 的 core / layer / prio / period / running / enabled | ~1,500 B |
| `provides` | 誰提供什麼（buffer / JSON / 數值） | ~900 B |
| `storage` | FAT 擁有者、`/ro` vs `/data`、`boot`（`prov`／`fmtq`／`degr`／`fw_new`）、`fmt`、free、pending、`sd{en,mnt,mb,vfs_mb,drv,fr,probe,sv_err,err,drives}` | ~400 B |
| `cfg` | 兩層 config 的載入結果：`miss`（缺檔）/`bad`（壞 JSON）/`ver`/`def`（用預設）/`inv`（不合法）/`unk`（不認識的鍵） | ~200 B |
| `log` | log 管道：`cap`（hook 裝了？）/`run`（consumer 起了？）/`lvl`/`mask`/`buf`/`used`/`peak`/`produced`/`sent`/`dropped`/`busy`/`offline` | ~250 B |
| `rt` | 執行期 FreeRTOS task 表（name / prio / stack HWM），要 `CONFIG_FREERTOS_USE_TRACE_FACILITY` | ~500 B |
| `ncm` | **模組診斷**（唔係播放模式）：`arena`／`used`／`live`／`frames`／`backend`／`period_ms`／`task_core`＋`modules[]`（`name`／`fmt`／`bytes`／`ok`／`bad`／`strikes`／`kind`／`core`／`layer`／`prio`／`fps`／`px`／`budget_us`／`manifest`／`cmds`／`attached`） | 1,000–2,600 B |
| `net` | IP / MAC / link 狀態（只在 P4） | ~300 B |

**空 KEY ＝ 全部**，所以加起來 ≈5.8 KB，而回覆幀上限是 `NC4_REPLY_JSON_MAX` = 2,600 B。
所以「空 KEY」的語意是**盡力而為**，不是「保證全部」：

- 砌得落就照砌，砌唔落就**停手**，改回一個**合法**的物件
  `{"truncated":1,"cap":2600,"tips":"keys=sys,storage,cfg,log,mem,provides,tasks,ncm 分批問"}`。
- 順序是**由便宜到貴**（sys → storage → cfg → log → rt → mem → provides → tasks → wifi → net），
  之後才是**元件自註冊**的區塊（2026-11-28 起；目前只有 `ncm`，見 `nc_status_register()`）。
  所以截斷時你**一定**拿到便宜那幾份，最貴的（`ncm`）最先被切走。
- 想要全部就**分批問**：先 `keys=sys,storage`，再 `keys=cfg,log`，再 `keys=tasks`，再 `keys=ncm`。
  每份都遠低於 2,600 B，一定完整。
- `keys=?` 回可用 KEY 清單（唔會回內容），用來探測這版 firmware 支援哪些區塊。

> `ncm` 只喺 **ncm 任務真係起咗**（`/data` 掃到 `.nct`／`.nce`）才有這個 key；
> release 映像冇 ncm，所以 `keys=ncm` 會回空。它答的是「模組載入器而家點」，
> 同 pixel 的「播放模式」（`0xF06D SHOWMODE`／`registry.list`）係兩件完全唔同嘅事。
>
> 為什麼不把上限提到 8 KB？因為回覆幀要放進 `NC4_MAX_FRAME`（8,205 B），
> 而那個 8,192 是**經驗參數**（見 [frame.md](frame.md)），不是可以隨便借的空間。
> 一份 5.8 KB 的 status 會把整條線的 tx 佔住幾十 ms，其他回覆全部排隊 ——
> 分批問反而快。

### FAT 為什麼不用新指令

換 FAT 的擁有者不需要新指令號 —— 那是「一個具名的狀態」，走既有的
`0x1103 STATUS_SET`：`{"System":{"file_mode":1}}`。
「下次開機重建 FAT」也一樣走 `0x1103`：`{"System":{"fs_format":1}}`（見 §2）。

讀取（`0x2005`）**任何模式都答得到**：主機擁有 FAT 時走唯讀視圖（`/ro`），
回覆的 `pending=1` 表示「可能過期或半截」；裝置接管時走 `/data`，`pending=0` 是真值。
只有**寫入**才需要 `file_mode=1`。設計與實測見
[../03_notes/fat-ownership.md](../03_notes/fat-ownership.md)。

### 測試專用（`0xFxxx`，可隨時刪）

> ⚠️ **這一整段是假的。** `0xFxxx` 不是產品契約、不在上游 `slave/schema/*.json` 裡、
> 也不保證跨版本存在。它們只是「量測某個機制有沒有真的做到」的工具：
> 吞吐、零複製、雙核 hub 交換、慢工作延後。**要接產品的東西，一律不要用 `0xFxxx`。**
>
> **`0xF005` DEV_SLOW 與 `0xF006` UART_BENCH 已刪除**（2026-11-04）。
> 它們是為了證明「慢工作佇列」有效而存在的假工作；而指令層本來就是嚴格一問一答，
> 「慢指令擋住後面的指令」這個問題**天然不存在**（見 [execution-rules §7](../03_notes/execution-rules.md)）。
> 慢工作佇列（`slow_worker` + `nc_hub` jobs）亦一併移除。
>
> ⚠️ **2026-12-30 現實**：`0xF0xx` 之中有 15 條仍然住 production component，release
> 有 content 就會註冊（見下面「release 仍會註冊嘅 0xF0xx」）；呢個同「測試可隨時刪」
> 有張力，未清之前唔好當全部 0xF0xx 都係假。

| CMD | 用途 |
|---|---|
| `0xF001` DEV_BENCH | `size(u16) iters(u16) mode(u8)` → `0xF002` JSON。mode 0=decode、1=pack（純 CPU，不碰 flash／網路）。舊的 2=erase 4K、3=write 4K、4=erase 64K **已移除**：任何通道打一幀就能擦 OTA slot |
| `0xF002` DEV_RSP | 上述回覆（`str_u16len` JSON） |
| `0xF003` HUB_BENCH | `iters(u32) [mode(u8)]` → `0xF004` JSON：雙核 hub 交換量測（writer core1 / reader core0）。`mode` bit0=1 用舊版次序（deadline 太晚）重現 read=0，回歸測試用 |
| `0xF004` HUB_RSP | `{iters,read,us,per_sec,torn,w,w_full,r_null,exit:[w,r],late}`；`exit` 1=完成 2=逾時 3=等不到 start |
| `0xF007` TX_BENCH | `frames(u32) size(u16) mode(u8)` → `0xF004` JSON：**上傳**（打包＋送出）量測。mode 0=同核（同一 task 打包後送出）、1=分核（core1 打包進插槽、decode task 送出） |
| `0xF008` BUS_STATS | `[reset:u8]` → `0xF009` JSON：每條 bus 的 `{name,mode,frame,frames,mb,copied,parse_ms,us_per_frame,region,slots[],peak,reads,max_read,slot_full,tx,tx_max,max_dlen,max_ok}` + `resync`。`copied=0` 就是零複製；`max_read`／`peak`／`slot_full` 是**緩衝貼身化**的量測依據（見 [buffer-tightening.md](../03_notes/buffer-tightening.md)） |
| `0xF009` BUS_RSP | 上述回覆（`str_u16len` JSON） |
| `0xF00A` NET_TUNE | `split(u8) core(u8) [frame_align(u8)]` → `0xF004` JSON：只寫 NVS `net/frame_align`（`rx_split`／`rx_core` 已刪；前兩 byte 保持兼容、已忽略），**下次開機生效** |
| `0xF00B` UART_LOOP | `frames(u16) size(u16)` → `0xF004` `{sent,frame}`：由 **handler** 直接灌 UART 迴路。⚠️ handler 揸住 decoder 鎖，寫入期間 decode1 不能消費 → 只適合小量（≤ RX ring），量吞吐請用 `0xF00E` |
| `0xF00C` LOOP_STAT | 空 → `0xF004` `{rx,sent}`：UART 迴路已收到的幀數／串流已寫出的幀數 |
| `0xF00F` UART_INJECT | 原始 bytes → `0xF004` `{wrote:N}`：把 payload **原樣寫入 UART**（IO7→IO8 迴路）。用途是驗證雙核並行：注入一條慢指令（例如 `0xF001`）讓 decode1 卡住，同時量 core0 的 RTT |
| `0xF00E` UART_STREAM | `frames(u16) size(u16)` → `0xF004` `{started,frames,size}`：**由獨立 task** 灌 UART（唔揸 decoder 鎖），配合 `0xF00C` 取進度。`size ≤ 256` |
| `0xF01A` BIG_REPLY | `[n:u16]` → `0xF004`：回一條長度 n（預設 3,000）的字串，用來驗「回覆超限」。**n > 2,600 時預期收到 `{"err":"reply_too_big","need":n,"cap":2600}`**；n ≤ 2,600 時內容是 `x`（不是 JSON，只為驗邊界） |
| `0xF01B` LINK_FWD | `name_len(u16) name(bytes) frame(bytes)` → `0xF004` `{link,len,err,frames,bytes,drops}`：把一段**已打包好的 NC4 幀**交給指定 link（走 `nc4_link_send`，與 router 轉寄同一條路）。未知 link → `err=ESP_ERR_NOT_FOUND` |
| `0xF01C` MEM_BENCH | `[psram_kb:u16][iters:u16]`（預設 256 KB、4 次）→ `0xF004`：`{int:{kb,memset_mbps,read_mbps,copy_mbps}, psram:{...}, msync_us, msync_err, sum}`。量 internal／PSRAM 實際頻寬與 cache flush；用來決定 PSRAM 可否做 framebuffer |
| `0xF01D` TILE_BENCH | `[total_kb:u16][tile_kb:u16][iters:u16]`（預設 40/8/8）→ `0xF004`：`{total_kb,tile_kb,iters,full_us,tile_us,full_mbps,tile_mbps,ratio_x10}`。整幀 streaming vs 分塊（cache-hot）的實測；證明單 pass 是 bus-bound、tiling 只快 1.3× |
| `0xF050` CPU_BURN | `[iters:u32]`（預設 50,000）→ `0xF004` `{iters,us,sum}`：native C 版 LCG 迴圈（同外掛 `bench_task.wat` 同 workload），用嚟量 wasm 直譯 vs C 的實際倍數。2026-11-17 S3 實測 50,000 次：C 1,683 µs、wasm 24,887 µs（≈14.8×），checksum 一致 |
| `0xF060` MATRIX | `op(u8) [args]` → `0xF004` JSON。像素效果**生產者**（`pixel` 任務；`CONFIG_NETCORE_PIXEL`）。op：`0` STATS、`1` effect(u8)、`2` dither(u8)、`3` color(r,g,b)、`4` gain(u8)、`5` fps(u16 LE)、`6` zone(idx,rate,phase,[bits])、`7` zmask(u8)、`8` bits(u8)、`9` speed(u16)、`10` zbits(8)、`11` zeff(idx,eff)、`12` zeffs(8)、`13` demo(on)、`14` wspeed(u16)、`15` zdither(8)、`16` frac(u8)。回覆見 [pixel-renderer.md](../03_notes/pixel-renderer.md) |
| `0xF061` RENDER | `op(u8)` → `0xF004` JSON。渲染**任務**（`render`）的狀態。`op=0` STATS：`{"producer":{…},"render":{…}}`；`op=1` 預留（回 ok）。見 [pixel-renderer.md](../03_notes/pixel-renderer.md) |
| `0xF062` PXBENCH | `[lanes:u8][px:u16 LE][frames:u8]` → `0xF004` `{lanes,px,frames,units,us_enc,us_mix,us_direct,us_packed,us_pack,us_merge,sram,max_fps_x10,pass50}`：像素編碼吞吐量測（唔需要燈板） |
| `0xF063` SINBENCH | `[iters:u16 LE]`（可省，預設 50000，夾 100..500000）→ `0xF004` `{"n","smp","lin":{"ns","err"}}`；`err` = milli-LSB（×100）。量**固件唯一的正弦**（`nc_px_engine_sin_lin`）的實機 ns/call ＋ 對 double 的最大誤差（65536 相位全掃）。舊的 q12／sin 已於 2026-11-23 刪除。見 [sin_bench/README](../../tools/hosttest/sin_bench/README.md) |
| `0xF064` PROGBENCH | `[px:u16][flags:u8]`（flags bit0=per-led、bit1=canvas 放 PSRAM）→ `0xF004` `{px,val_ns:{keep,math_now,square,pulse_wave,pulse,starter},plan_us,frame_ns,sram,per_led,canvas,pair12_ns,conv_ns,dither_ns}`：六工具的**實機**逐值＋plan／scatter＋12-bit 畫布成本 |
| `0xF065` EFBENCH | `[px:u16 LE][frames:u16 LE][vpp:u16 LE]`（frames=0 按 px 自動；vpp=每顆幾個值 1..4，可省＝1）→ **`0xF066`** `{px,fr,rep,nv,eff:{vpp,ev,vals_ns,stream_ns,fast_ns,psram,build_us:[4],per_val_ns:[4],gam_ns,gam_raw_ns},mem:{c8i,c8p,c12i,c12p,ifree,pfree},eval_ns,vals_ns,pair8,pair12,conv,pipe:{i8,p8,i12,p12,mix},chunk:{64,256,1024},jobs:{j2,j4}}`。**只測效果管線**：program 逐值／逐幀、8／12-bit 配對、12→8 捨入／抖動、internal／PSRAM／混合、分塊、多 job；`eff` 就係「每幀真的算 px×vpp 個值」那一段（`vals_ns` 無波表、`stream_ns` 生產路徑有 `% total`、`fast_ns` 無除法、`build_us` 四種波各建 256 值一次、`gam_ns` 每幀 ev 個值走 gamma 表、`gam_raw_ns` 同一批值只 `>>8` 唔做 gamma，兩者相減就係 gamma 的價錢）。`CONFIG_NETCORE_EFFECT_BENCH`（不需要 `NC_ENABLE_TESTS`）；見 [effect-perf.md](../00_pm/effect-perf.md) |
| `0xF067` PSRAMBENCH | `[size_kb:u16 LE][iters:u16 LE]`（預設 256 KB、8 次，夾 16..1024 KB、1..32）→ **`0xF068`** `{size,it,ok,int:{wr,rd,cp},psram:{wr,wr_cold,rd,rd_cold,cp},mix:{i2p,p2i,p2p},chunk:{1k,4k,16k,64k},msync_us:{c2m,m2c},msync_err}`（全部 MiB/s）。大 buffer 留 PSRAM、以 chunk 讀入 internal 的純搬運量測；`CONFIG_NETCORE_EFFECT_BENCH`；見 [effect-perf.md §9](../00_pm/effect-perf.md#L268) |
| `0xF069` PIPEBENCH | `[px:u16 LE][frames:u16 LE][mode:u8]`（mode 0=1 值/px wwww、1=3 值/px rgb、2=1 值/px w）→ **`0xF06A`** `{px,nv,mode,fr,rep,gen_us,pair_us:{range,table,rnd},conv_us,full_us:{range,table,rnd,ps},mem}`（µs）。9,600 個效果值→配對→12→8 的全流程；RGBW→I80 不在內。`CONFIG_NETCORE_EFFECT_BENCH`；見 [effect-perf.md §10](../00_pm/effect-perf.md#L315) |
| `0xF081` FPS | 無參數 → **`0xF082`** `{target_us,n,avg_us,sd_us,min_us,max_us,bad,starved,late,slack_us,catchup,overrun,sum_us,hist[64]}`：render 逐幀間隔統計；payload[0]=1 先清零。工具：`tools/fps_trace.py` |
| `0xF07B` FLATREAD | 無參數 → **`0xF07C`** `{ok,bytes,us}`：讀 `map/matrix.json`（量 FAT 讀速）；有 4 B size payload 就讀 `/flat_bench.bin`。量測用（pair 指令表） |
| `0xF06B` SHOWFRAME | 無參數 → **`0xF06C`** `{px,seq,mode,white,apply_us,hex}`（0xF06B 最近一幀 4 B/px hex；`nodata`／`big`）。production Show 的 live frame；`show` 指令表。見 [show-pipeline.md](../00_pm/show-pipeline.md) |
| `0xF071` PIPESTATS | 無參數 → **`0xF072`** JSON：`eff{pair}` 分段（avg/max/last）、`apply`／`white`／`commit`／`lat`、`render`（frame/enc/tx/fps）、`full`。三任務計時。 |
| `0xF073` PIPEBURN | `[seconds:u8]`（0=停）→ **`0xF074`** `{ok,burn_s}`；effect 暫時全速跑（pair/render 仍受環／50 fps 限制）。 |
| `0xF075` PIPERESET | 無參數 → **`0xF076`** `{ok,reset}`；清零分段統計。 |
| `0xF077` LAYOUTBENCH | 排版編譯器（`nc_px_layout`）真機量測 → **`0xF078`**；`CONFIG_NETCORE_EFFECT_BENCH` ＋ EffectPerf project（`modules/lab/components/effect_bench/nc_layout_bench.c`） |
| `0xF079` PIXDIAG | 一個指令答配置需要幾多記憶體、有幾多、爭幾多（px／lane 可設）→ **`0xF07A`** JSON（pair 表） |
| `0xF07D` FLATTIME | 量真實 layout 的 flatify 成本（runs → 6 B 表）→ **`0xF07E`**（pair 表） |
| `0xF07F` APPLYTIME | 同一份真實 layout，量 internal／PSRAM flat 表每幀 apply → **`0xF080`**（pair 表） |
| `0xF083` WRITEBENCH | 量 PSRAM 四種寫入寬度＋encode 散寫／多流讀（用真 DMA 槽 0 同真 px×4 buffer）→ **`0xF084`**；量測時會閃一兩下（pair 表） |
| `0xF085` MODE_FETCH_SELF | 無參數 → 同 cmd JSON `{ok,n,named,src}`（**`str_u16` 前綴**，同 `0xF088`；`/api/cmd` 的 `json` 欄解得到）。**自我取得模式**：板子用同一個 dispatch 表自己發 `0x3101`／逐筆 `0x3107`，收 `0x3102`／`0x3108`，整份寫入模式目錄（source=remote）。細節先收、最後才整份換（否則會把自己剛清空的目錄當答案）；換之前用 `fill_known` 補回目錄已知的 steps／maxF／名（**0 = 未知，唔好覆蓋已知**，見 [mode-catalog.md §9d](../03_notes/mode-catalog.md)）。 |
| `0xF086` MODE_CAT_RELOAD | 無參數 → 同 cmd JSON `{ok,n,src}`（**`str_u16` 前綴**）。由 `/data/cache/modes.ncst` 重新載入模式目錄（直接注入檔案之後用）。 |
| `0xF087` PLAY_END_SET | `[on_end:u8]`（0=loop 1=next 2=stop；空＝查詢）→ **`0xF088`** `{ok,on_end:"loop"|"next"|"stop",v}`。**手動選 mode 播完一圈之後**：循環同一隻（預設，mp 語義）／按 registry list 次序跳下一個／**停（凍結最後一格、唔熄燈）**。runtime 設定（RAM）；要持久就在 `registry.json` 加 `"on_end":"next"`／`"stop"`（reload 生效）。 |
| `0xF06F` RELOAD | 無參數 → **`0xF070`** `{"ok":1,"queued":"reload"}`；叫 content 任務下一幀邊界重新掃 `/pixel` 四層（改檔不重開）。見 [show-pipeline.md](../00_pm/show-pipeline.md) |
| `0xF06D` SHOWMODE | `[mode_id:u8]` → **`0xF06E`** `{ok,queued,mode,white}`；排隊切換 mode，show loop 喺下一幀邊界 rebuild plan（唔會同 decode task 同時改 plan）。見 [show-pipeline.md](../00_pm/show-pipeline.md) |

#### release 仍會註冊嘅 0xF0xx（2026-12-30 盤點；歷史包袱）

`NC_ENABLE_TESTS=OFF` **唔等於**「映像裡面冇 0xF0xx」。以下係 production component／
main 內仍然註冊嘅測試域 handler（有 `CONFIG_NETCORE_CONTENT=y` 同對應 task 有 build 時）：

| owner 表 | cmd（request → reply） | 檔案 | gate |
|---|---|---|---|
| `mode` | `0xF085`→`0xF085`、`0xF086`→`0xF086` | `components/sys/mode/nc_mode_action.c` | 無；`sys/mode` 永遠編入 |
| `content` | `0xF06D`→`0xF06E`、`0xF06F`→`0xF070`、`0xF087`→`0xF088` | `components/tasks/render_task/nc_px_content_action.c` | `CONFIG_NETCORE_CONTENT`＋render_task 有 build |
| `pair` | `0xF06B`→`0xF06C`、`0xF071`→`0xF072`、`0xF073`→`0xF074`、`0xF075`→`0xF076`、`0xF079`→`0xF07A`、`0xF07B`→`0xF07C`、`0xF07D`→`0xF07E`、`0xF07F`→`0xF080`、`0xF081`→`0xF082`、`0xF083`→`0xF084` | `components/tasks/pixel_paint_task/nc_px_paint_task.c` | `CONFIG_NETCORE_CONTENT`＋pixel_paint_task 有 build |
| `bench` | `0xF062`→`0xF004` | `main/main.c`（`s_pxbench_table`） | `CONFIG_NETCORE_PIXEL && (CONFIG_NETCORE_PXBENCH \| defined(NC_TEST_ALLOW_0))`；`PXBENCH` default n → 正常 release 冇 |

- **有 content 嘅 release = 15 條 handler**（2 mode＋3 content＋10 pair）；冇 content 就 2 條；
  有 render 但冇 paint = 5 條。`0xF062` 係 release 可選（`PXBENCH=y`＋pixel）先多 1 條。
- `0x18xx`：release **0 條**；`0x1811`–`0x1813` handler 同 `0x1814` 回覆全部只喺
  `modules/lab/components/test_action`（`NC_ENABLE_TESTS`）。
- 只 `--tests`：`test_action`（`0xF001`–`0xF00D`、SD bench 等 72 個 entry）＋`jpeg_bench`
  （`0xF090` 起 14 條）；`modules/lab/components` 只喺 `NC_ENABLE_TESTS` 加入。
  （`test_action` 有重複 ID：`0xF050`／`0xF02B`／`0xF02F` 會喺同時開對應 test id 時撞；
  先登記 win，只影響 `--tests` 組合，唔關 release。）
- 特殊量測映像（唔係 `--tests`、亦唔係正常產品）：`EffectPerf` project＋
  `CONFIG_NETCORE_EFFECT_BENCH=y` 先有 `0xF065`／`0xF067`／`0xF069`／`0xF077`
  （`modules/lab/components/effect_bench`）；repo 冇 checked-in project。
- **呢 15 條係歷史遺留、唔係「可隨時刪」**：WebMaster 生產 UI 實際靠 `0xF06B`（live frame）、
  `0xF06D`（切 mode）、`0xF06F`（reload）、`0xF087`（play-end）、`0xF071`（stats）。
  要清就要先搬去 lab 或加 gate／改 UI；2026-12-30 本次只搬非測試產品 handler，**未改任何
  測試 gating**，此項待用戶決定。

> ⚠️ 新增測試指令之前先查号：**指令碼重複時只會保留先登記的那一個**（`nc_action_init()`
> 會在開機 `ESP_LOGE` 並丟棄後來者）。表由各 component 嘅 constructor 自己登記，
> **次序跟 link 次序**，唔再係 core → bench → test_action；所以新指令必須自己查重
> （`grep` 全部 `NC_ACTION_TABLE_DEF` 或者用 `nc4.py` 對表）。**SD bench（0xF012–0xF019）
> 2026-11-30 已搬入 lab 的 test_action 表**（原本喺 main）；0xF005／0xF006 是
> 2026-11-04 刪除的舊號，不要再復用。

`0xF004` 是共用的回覆號（HUB / SLOW / UART / TX / NET_TUNE / BIG_REPLY / LINK_FWD 都用它），
因為它們都是「量測結果」。

### 名稱一律照上游，不要自己發明

上游 `mp_Net-Core/slave/schema/*.json` 是**權威表**（含 payload 的欄位名、型別、順序）。
我們的 `#define NC4_CMD_*` 只是給 C 用的別名，**數值與名字都要跟上游一致**；
不一致的地方就是 bug（主機端會照 schema 發，對不上就整條指令失效）。

`sys` 域（`slave/schema/sys.json`）現況對照：

| CMD | 上游名字 | 我們 | 備註 |
|---|---|---|---|
| `0x1001` | DISCOVER | ❌ | 從機不需要主動發現 |
| `0x1002` | SLAVE_ANNOUNCE | ✅ | 開機廣播公告（單向、**唔回**）；payload：`ver u8, cid u16, role u8, mac[6], fw u32, app u32`（18 B） |
| `0x1004` | SYS_CTRL | ❌ | `wifi_enable` / `core_control`，等 WiFi 落地 |
| `0x1005` | SYS_TASK_QUERY | ✅ | 空 payload → `0x1006` |
| `0x1006` | SYS_TASK_RSP | ✅ | `tasks_json`（`str_u16len`） |
| `0x1007` | SYS_TASK_SET | ❌ | `task_name` + `affinity_c0` + `affinity_c1`；**要做執行期改核就接它**（本地已冇對應 API，見下方註） |
| `0x1008` | WIFI_CTRL | ❌ | 等 WiFi |
| `0x1009` | WEB_CTRL | ❌ | |
| `0x100A`–`0x100C` | TIME_SYNC / TIME_SYNC_RSP / TIME_OFFSET_APPLY | ❌ | 多節點同步時間 |
| `0x100D` / `0x100E` | IDENTIFY_REQ / IDENTIFY_RSP | ✅ | **搜尋掃描**：REQ 廣播（`ver u8, reply_cid u16, timeout_ms u16, force u8`）；RSP 抖動後單播回 reply_cid（26 B）。詳見 §廣播政策 |
| `0x100F` | REBOOT | ✅ | `delay_ms(u32)`，已照上游 |
| `0x1010` / `0x1011` | WREPL_CTRL / WREPL_RSP | ❌ | 無線替換（舊專案的 hot-swap） |
| `0x1012` / `0x1013` | NET_START / NET_START_RSP | ❌ | |
| `0x1014` / `0x1015` | GET_IP / IP_RSP | ❌ | 目前 IP 走 `0x1101 STATUS_GET` |
| `0x1016` | SET_MASTER | 🟡 | `master_cid(u16)`；缺 `master_mac`／`role`／`pair_claimed`（見 [`command-matrix.md`](command-matrix.md) §6） |
| `0x1017` / `0x1018` | WEBUI_CTRL / WEBUI_RSP | ❌ | |
| `0x1019` | （上游沒有） | ⚠️ | 曾用作 `RESET_TO_DOWNLOAD`，**已刪**；這個號留給 `ASSET_RELOAD`（見 §3） |

### 廣播（`addr = 0xFFFF`）政策 —— 2026-12-01 用家定案

**FF 絕大多數情況唔回應；暫時只有 `0x100D` 會喺廣播下產生回覆。**
> ★ 講清楚：**FF 廣播本身零回覆**——節點收到 `0x100D` 之後，`0x100E` 係**單播去 payload 嘅 `reply_cid`**，唔係回 FF。工具預設 `reply_cid=0x0001`（具體 cid）。

| 政策 | 指令 | 行為 |
|---|---|---|
| `NC_ACT_BCAST_DROP`（**預設**） | 所有未登記例外的指令（`0x1101 STATUS_GET`、`0x3103 MODE_GET`、`0x1105 ROUTE_GET`…） | 收到 FF：**唔執行、唔回**（計數 `nc4_bcast_dropped()`） |
| `NC_ACT_BCAST_EXEC_SILENT` | `0x3105 MODE_SET`、`0x3106 MODE_STOP`、`0x1002 SLAVE_ANNOUNCE` | 收到 FF：**執行、回覆丟棄**（節點一齊轉 mode，但冇人回） |
| `NC_ACT_BCAST_REPLY` | **只有 `0x100D IDENTIFY_REQ`** | 執行；handler 自己用 payload 嘅 `reply_cid` 單播回 `0x100E`，**唔會用 FF 回** |

實作：`nc_action_t` 維持 3 欄；廣播例外表另外登記（`NC_ACTION_BCAST_DEF(rules)`，
預設 DROP）→ 新指令默認安全，唔使改幾百條現有表。

**去重（`force` 的意思）**：節點對**同一個問者**的廣播點名有記憶
（`disc_ff_recent()`：USB 用 link 名、有 source MAC 就用 MAC），回過就**唔再回**
——所以「廣播點名冇回覆」不代表節點唔在，只代表**佢上次已經答過你**。
要它再答一次就帶 `force=1`（會先清記錄再回）。

> 客戶端實務：重連時**先記住學過的 cid**、用普通單播請求驗證（例如
> `0x1101 STATUS_GET sys`），驗證唔到（換機／換 port）才 force 重點名。
> WebMaster 2026-12-07 就是這樣修：唔會再把「唔回」當成失敗。

**抖動＋重試**（照 `mp_Net-Core` 2026-10 真機定案）：
- `timeout_ms` = 抖動視窗；節點喺窗內抽 **k=1** 個隨機時刻回覆（真隨機 `esp_random`；舊項目預設單次，漏的靠主控再掃）。
- `timeout_ms = 0` → 立即回（舊客戶端兼容）。
- `reply_cid = 0xFFFF` → FF 回覆模式：**同一個問者 MAC 只回第一次**（保留最近 4 個、冇時間窗、`force=1` 重發；冇 MAC 的傳輸 fallback link 名）；
  `reply_cid = 具體 cid` → 定向點名，每次都回。
- **非阻塞**：handler 只排程（`nc4_defer` 小 ring，depth 8），由解碼迴圈到期送；
  pending 記錄「排程當下的 send 出口」，避免到期時回錯對象。
- 主控掃描重試：`tools/nc4_identify.py` 一輪冇新增就停（最多 `--rounds` 輪＋隨機退避）。

> ⚠️ 查詢類廣播改為 DROP 之後，**唔可以再用「broadcast STATUS_GET」探測節點**；
> 查詢要走 unicast，或者用 `tools/nc4_identify.py` 搜尋掃描（唔使事先知 cid）。

> **`0x1005` / `0x1006` / `0x1007` 是一組**：查、回、設。我們只做了前兩個。
> `0x1007` 之所以未做，是因為**本地根本沒有換核 API** —— `nc_task_set_core()` 已刪，
> 核心在開機時由宣告的 affinity ＋ router 定死。要做遠端改核，先要有執行期換核的機制，
> 那是比「加一條指令」大得多的事。


---

### OTA 的時間語義（2026-11-17 實測）

- **`0x2201 OTA_BEGIN` 的 ACK 是同步 erase 之後才發**：韌體先 `esp_ota_begin()`，
  它會抹 `ALIGN_UP(image_size, 4 KB)`。S3 實測 **≈237 KB/s**：
  1.2 MB 映像 → **~5.2 s**；327 KB → ~1.4 s。主機的 BEGIN timeout 要按映像大小估
  （`tools/ota.py`：`10 s + size/100 KB`），唔可以硬編 5 s —— 硬編 5 s 會令「大少少」
  的映像回 `no reply`（2026-11-17 就是這樣卡了 test 映像；見 status §7.81）。
- **超時 ≠ 失敗**：ACK 遲到時，隨後用 `0x221A STATE` 會見到 `writing=1`，
  `0x2218 PROGRESS` 的 `image_size` 已入帳、`written=0`；可以當作已開始繼續寫。
- **中斷／超時留下的 session**（`state=writing`）要先送 `0x2205 OTA_ABORT` 清掉
  （`tools/ota.py --abort`），否則下一次 BEGIN 回 `err_begin_partition_conflict`。
- **`0x2203 OTA_END` 亦會驗整份 image**（`esp_ota_end`）：1.2 MB 約 1–2 s，
  主機 timeout 用 15–30 s。

---

## 3. 「不得不加」的指令（目前只有一個）

| 需求 | 為什麼沒有替代 | 建議落點 |
|---|---|---|
| **ASSET_RELOAD** | 舊版改完 assets 只能 `0x100F REBOOT`。C 版的資產在使用者的隨身碟上，拖完檔要能**不重開機**就生效；而且 reload 需要「卸載 → 驗證 → 換上 → 失敗保留舊版」這一串語義，REBOOT 表達不了 | **`0x1019`**（sys 域，`0x1018` 之後的第一個空號） |

`0x1019` 原本被我拿去當 `RESET_TO_DOWNLOAD`，已刪除 —— 現在空著，正好給它。

### 已知但**不**需要新指令的

| 需求 | 用什麼 |
|---|---|
| 韌體更新 | `0x22xx OTA`（已實作） |
| 查記憶體 plan / buffer 統計 | `0x1101 STATUS_GET keys=mem` |
| 查模組（kind / 資源 / 指令 / 綁核） | `0x1101 STATUS_GET keys=tasks` |
| 查「誰提供什麼」（buffer / JSON / 數值） | `0x1101 STATUS_GET keys=provides` |
| 查任務與綁核 | `0x1005 SYS_TASK_QUERY` |
| 改 master 位址 | `0x1016 SET_MASTER` |
| 檔案傳輸 | **CDC FAT**：`0x2001`–`0x2003`＋`0x2007`–`0x200B`（冇 USB driver 都通）；有 USB 嘅板可選 MSC（拖檔） |
| 效能量測 | `0x1811`–`0x1814`（`bench.json` 協議；目前只喺 `--tests` 的 `test_action`）＋ `0xF001`（開發用） |

> **冇 directory listing 指令**：跟 mp 一樣，`0x200B FILE_SCAN` 會 walk `/data`
> 並寫出 **`/cache/manifest.ncst`（`NCMANIF`）**；主機用 `0x2007 FILE_READ`
> 讀一次就砌到樹。`0x2005` 只答單一 path。
>
> **2026-12-07 起索引會自動更新**：`0x2003 FILE_END`／`0x2009 FILE_DELETE`／
> `0x2008 FILE_CONFIRM` 只排隊，decode tick 套用一筆（實測 0.5 s 內）；所以
> 工具／指令上傳**唔需要**再叫 `FILE_SCAN`。只有「開機第一次見到冇索引檔」
> 同「`0x200A FILE_UNDO`」會全量重建。格式見
> [state-storage-format.md §14](../03_notes/state-storage-format.md)。
> 詳細語義見 [../03_notes/file-transfer.md](../03_notes/file-transfer.md)。

### 檔案寫入的 .bak / pending 語義

`FILE_END` 不會直接覆蓋舊檔：舊檔先 rename 成 `<path>.bak`，新檔才上位。
`pending = .bak 存在`；UI 可以提示「待確認」：

- `0x2008 FILE_CONFIRM` → 刪 `.bak`（正式生效）
- `0x200A FILE_UNDO` → 刪新檔、`.bak` 改回原名（回滾）

首次寫入（本來冇檔）唔會有 `.bak`，所以 `pending=0`。

---

## 4. 逐群組覆蓋盤點（2026-12-30；mp 12 個 schema 共 113 條）

> 來源：`mp_Net-Core/slave/schema/*.json`＋`slave/action/*.py`；esp 用 `git grep`
> 實際 cmd ID／handler 表核對（唔靠舊註釋）。圖例：✅ 有 handler／會發回覆；
> 🟡 只在 `--tests`；❌ 未實作；⏭️ 明確唔遷移。

| 群組 | mp 條數 | esp 已支援 | 實際位置 | 缺口 |
|---|---:|---|---|---|
| `sys` `0x10xx` | 23 | 7：`0x1002`／`0x1005`／`0x1006`／`0x100D`／`0x100E`／`0x100F`／`0x1016` | `action/sys_action`（`0x1006` 由 `0x1005` 發） | 16：`0x1001`／`0x1004`／`0x1007`／`0x1008`／`0x1009`／`0x100A`／`0x100B`／`0x100C`／`0x1010`／`0x1011`／`0x1012`／`0x1013`／`0x1014`／`0x1015`／`0x1017`／`0x1018` |
| `status` `0x11xx` | 4 | 4：`0x1101`／`0x1102`／`0x1103`／`0x1104` | `action/status_action`（`0x1101`／`0x1103`；`0x1105` ROUTE 都喺度；`0x1104` 只係回覆） | 0（另 `0x1105`／`0x1106` ROUTE 係 esp 擴充，唔喺 mp schema） |
| `heartbeat` | 2 | 0 | — | `0x1201`／`0x1202` |
| `now` | 3 | 0 | — | `0x1301`–`0x1303` |
| `hw` `0x14xx` | 9 | 3：`0x1401`／`0x1402`／`0x1409` | `hw_action`（`0x1409` 由 query 發） | `0x1403`–`0x1408` ⏭️（baud 由 config；用戶定案唔遷移） |
| `waiting_to_trash` | 2 | 0 | — | `0x1501`／`0x1502`（`nc_ui_spec.c` 的 `0x1501` 只係 UI `on_press` 例子字串，唔係 handler） |
| `bench` `0x18xx` | 4 | 🟡 4：`0x1811`–`0x1814` | `modules/lab/components/test_action`（`0x1814` 由 `bench_report` 發） | release 未註冊；要 `--tests` |
| `file` `0x20xx` | 16 | 12：`0x2001`–`0x200B`、`0x2004`／`0x2006`／`0x2010` | `file_action`（另 `0x200C` MKDIR 係 esp 擴充） | `0x200D` MOVE、`0x200E`／`0x200F` PARTIAL、`0x2011` PROMOTE |
| `ota` `0x22xx` | 21 | 15：`0x2201`–`0x2207`、`0x2210`／`0x2211`、`0x2218`–`0x221C`、`0x2220` | `ota_action` | `0x2212`／`0x2213` LAST、`0x2214`／`0x2215` PARTITION_STATUS、`0x2216`／`0x2217` VERIFY |
| `stream` `0x30xx` | 8 | 0 | — | 全部（舊 mp 串流；esp 用 player pipeline，未做呢組協議） |
| `pixel` `0x31xx` | 8 | 8 | `action/pixel_action`（見 §1.1.3） | 0（語義偏差：brightness／MODE_STOP ACK／count 250／type=0／DEV 未做） |
| `audio` `0x32xx` | 13 | 0 | — | 全部（esp 有 `sw/player` 解 MP3，但未接 audio 協議） |
| **合計** | **113** | **49 release＋4 tests-only＝53**（release 有 content 時完全缺 64） | | |

> 註：呢個「49」只計 mp 113 條 schema 範圍；**未計** esp 擴充（`0x1105`／`0x1106` ROUTE、
> `0x200C` MKDIR）同 release-resident 15 條 `0xF0xx`（見 §3）。

**`components/action/` 對照（2026-12-30）**

| component | 域／cmd | 狀態 |
|---|---|---|
| `file_action/` | `file` 9 條 schema handler＋`0x200C` MKDIR（esp 擴充）；回覆 `0x2004`／`0x2006`／`0x2010`，另沿用 `0x1104` | ✅ |
| `hw_action/` | `0x1401`／`0x1402`（＋`0x1409` 回覆） | ✅ |
| `ota_action/` | `ota` 15 條 | ✅ |
| `pixel_action/` | `pixel` 8 條（`0x3103`／`0x3105`／`0x3106` 要 render_task＋CONTENT） | ✅ 2026-12-30 |
| `sys_action/` | `sys` 6 條（`0x10xx`）＋discovery 狀態／FF 節流 | ✅ 2026-12-30 由 `main.c` 搬入 |
| `status_action/` | `status` 3 條（`0x1101`／`0x1103`／`0x1105`；`0x1104` 只係回覆） | ✅ 2026-12-30（`0x1103` 原住 `file_action`） |
| `bench_action/` | `0x1811`–`0x1814` | ⬜ release 未註冊；住 `modules/lab/components/test_action` |
| `audio_action/`／`stream_action/`／`now_action/`／`heartbeat_action/`／`waiting_to_trash_action/` | 對應群組 | ❌ 功能未實作，未有 component |

> **以 mp 12 個 action 模組計**：esp 而家有 `file`／`hw`／`pixel`／`sys`／`status`
> 五個對應 component，另 `ota_action` 係 esp 有而 mp 冇 action 模組（mp 只有 schema）。
> 其餘 **7 個**（`bench`／`net`／`audio`／`stream`／`now`／`heartbeat`／
> `waiting_to_trash`）未有 component。**`net_action/` 唔對應獨立 schema 群組**：
> mp `slave/action/net_actions.py` 註冊嘅 9 條全部係 `sys` 域命令（`0x1002`／
> `0x100D`／`0x100E`／`0x100F`／`0x1010`／`0x1012`／`0x1014`／`0x1016`／
> `0x1017`）；esp 冇另外開 net 域，已實作嗰啲住 `action/sys_action`。

**下一步建議（未做，等需求拍板）**

1. `bench_action`：把 `0x1811`–`0x1813` 由 lab 搬入 release（約 60 行）；
   要先決定 release 要唔要保留 bench 指令。
2. 功能實作（唔係搬位）：`stream`／`audio`／`now`／`heartbeat`／`waiting_to_trash`
   目前完全冇 handler；`file` 4 條、`ota` 6 條、`sys` 16 條係未實作。
3. `0x33xx` motor 已在 §1.1.2 分配但兩邊都未落地，亦唔喺 mp schema。
