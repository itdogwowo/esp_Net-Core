# 測試台（WebMaster）— 設計與改造計劃

> 一句話：把「agent 出清單 → 用戶逐項試 → 返嚟口述」變成
> **計劃檔 → 一鍵送出 → 剔結果 → 交接報告 → agent 直接讀**。
>
> 現況：**P1 已實作**（2026-11-29）。入口＝ WebMaster 左欄「測試」（`http://127.0.0.1:8011/#test`）。

---

## 1. 為什麼要改

| 現在（`docs/00_pm/verify.html`） | 問題 |
|---|---|
| 靜態 checklist，指令要自己複製去終端 | 每次都要開終端、貼命令、對 port |
| 回覆要自己抄／截圖 | 交接有損耗，數字容易抄錯 |
| 人手剔 ✓／✕，冇結構 | agent 收到嘅係一段文字，要再 parse |

WebMaster 已經有：序列埠管理、`POST /api/cmd`（送 NC4 幀）、`/ws/log`（即時 log）、
現成 UI 骨架（`static/` 冇 build step）。所以**唔另開一個 server**，直接喺 WebMaster
加一頁「測試台」，把「送」同「記」放埋一齊。

## 2. 使用流程（user story）

1. agent 寫 `web_tools/testplans/<name>.json`：每步有指令、觀察重點、自動檢查。
2. 用戶開 `http://127.0.0.1:8011/#test`，逐項：
   - 按 **送出** → 頁面直接顯示回覆（JSON／hex／耗時）；有 `check.regex` 就標
     「✓ 符合預期／✗ 唔符合預期」（只係提示，**人手判斷為準**）。
   - 睇實物（燈／螢幕／風扇…），按 **正常／異常／唔確定**，有問題寫備註。
3. 全部做完按 **全部完成 → 交接** → 寫
   `artifacts/qa/testlab/<plan>-<ts>.json`（機讀）＋ `.md`（人讀，有「要跟進」段）。
4. agent 讀 `.md`／`.json` 跟住修，唔需要用戶再打一次。

## 3. 計劃檔 schema

```json
{
  "version": 1,
  "id": "supermini-16lane",
  "title": "SuperMini 16 lane × 600 px：燈／邊界實測",
  "board": "ESP32-S3-SuperMini",
  "project": "ESP32-S3-SuperMini-16lane",
  "intro": "一兩句：這份計劃驗什麼、板係點接。",
  "steps": [
    {
      "id": "mode-1",
      "group": "B. 燈（要你睇）",
      "title": "切 mode 1（rgb_breath）",
      "send": { "cmd": "0xF06D", "payload_hex": "0100", "timeout": 6, "expect": ["0x1102"] },
      "check": { "regex": "\"queued\"\\s*:\\s*1" },
      "watch": "6 條鏈同步呼吸；GPIO48 嗰粒跟同一節奏。"
    },
    { "id": "led-all", "group": "B. 燈（要你睇）", "title": "每條鏈 20 顆全亮",
      "manual": true, "watch": "20 顆都要亮、同色、冇斷格。" }
  ]
}
```

| 欄位 | 必 | 說明 |
|---|---|---|
| `send.cmd` / `payload_hex` | 有指令時 | 直接交 `POST /api/cmd`（NC4 幀） |
| `send.expect` | 選 | 等邊個回覆 cmd（例如 `0x1102`）；唔填等任何 |
| `send.timeout` | 選 | 秒；慢命令（`0xF062`）要 90 |
| `check.regex` | 選 | 對**回覆 JSON** 做 regex；符合＝✓ 提示 |
| `manual: true` | 選 | 純觀察（冇指令），UI 顯示「純觀察」 |
| `watch` | **必** | 用戶要留意嘅現象；UI 用「👀 觀察」突顯 |
| `group` | 選 | 分區標題（UI 會分節） |

## 4. API（P1，已接）

| Method | Path | 作用 |
|---|---|---|
| GET | `/api/test/plans` | 列出 `web_tools/testplans/*.json` |
| GET | `/api/test/plan?file=` | 讀一份計劃（唔指定＝最新改過的） |
| POST | `/api/test/report` | 寫交接報告（JSON＋MD），回 paths／summary／md 正文 |
| POST | `/api/cmd` | （既有）送 NC4 幀、收回覆 JSON／hex |

## 5. 報告檔（交接契約）

`artifacts/qa/testlab/<plan>-<ts>.json`：

```json
{
  "version": 1,
  "plan": { "id": "...", "title": "...", "board": "...", "project": "..." },
  "device": { "chip": "esp32s3", "fw": "b888ad1-dirty", "app": "...", "idf": "v6.1.1", "rst": 11 },
  "startedAt": "2026-11-29 01:02:10",
  "finishedAt": "2026-11-29 01:02:16",
  "summary": { "ok": 9, "bad": 0, "unsure": 0, "todo": 0 },
  "steps": [ { "id": "...", "title": "...", "verdict": "ok|bad|unsure|",
               "note": "...", "auto": "✓ 符合預期", "sentAt": "...",
               "replyCmd": "0x1102", "replyLen": 196, "elapsedMs": 14, "error": "" } ]
}
```

`.md` 同內容的人讀版，尾段有「## 要跟進」列出 `bad`／`unsure` 的步驟＋備註。

## 6. 已做（P1）／未做（P2、P3）

**P1（2026-11-29，已驗）**
- `web_tools/testplans/supermini-16lane.json`（9 步，含 3 步純觀察）。
- `static/js/97-test.js`＋`index.html`「測試」頁；一鍵送出、回覆顯示、自動 regex 提示、
  人手判斷、備註、進度、localStorage 續做、交接報告（頁面直接顯示 md）。
- `server.py`：`/api/test/plans`、`/api/test/plan`、`/api/test/report`。
- 真機驗過：送出 `0x1101 sys` → 14 ms 回覆；9/9 剔完 → 報告落
  `artifacts/qa/testlab/supermini-16lane-20261129-010216.md`。

**P2（建議下一步）**
- 由 `verify.html`／`verify-results.json` 自動生成計劃（唔再手寫）。
- 報告歷史：列表＋「同上次比」diff（邊步由 ok 變 bad）。
- 異常步驟一鍵複製去 status §／issue 草稿。
- 截圖附件（`<input type=file>`，存 `artifacts/qa/testlab/…-attachments/`）。
- agent 端 watch：新報告出現就自動讀（唔需要用戶講）。

**P3**
- Web Serial 離線版（冇 WebMaster 都跑得；單檔 HTML）。
- 把測試台接去 DSH GUI 側欄（需要 DSH plugin，未做）。

## 7. 限制／風險

- 測試台只係 `/api/cmd` 的包裝：**冇 magic**；慢命令要自己寫夠 timeout。
- `0xF062` 16×600 一個 boot 只跑一次（計劃檔已寫警告；再跑有機會卡死）。
- 「自動 ✓」只係 regex 提示，**唔等於驗收**；人手判斷嗰層才係權威。
- 報告寫喺 `artifacts/`（gitignore）；要留證據就喺 status § 記低重點。
