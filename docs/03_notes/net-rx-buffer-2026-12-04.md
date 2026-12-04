# 網絡 RX 緩衝：每條 line 實際用幾多、最少可以幾多（2026-12-04）

> 問題（用家）：「網絡線路是 8K 緩存，無線和有線都是 8K，所以 S3 直接爆炸。
> 想調少，但第一步想知有線最少可以多少仍然保持足夠速度。」
>
> 結論先講：**文件上的「8K」只是 slot；每條 TCP line 實際佔 32,820 B**
> （slot FIFO 16,410 ＋ parser ring 16,410）。呢個設計係**速度最優**，但**記憶體不是最優**：
> 縮到 20.5 KB 會慢 13%，再細就急速變慢（2.8 KB 級 → 0.9 MB/s）。
> 真正省記憶體要改架構（frame-aligned 零複製），唔係調 config。

- 量測日期：2026-12-04
- 板：ESP32-P4-ETH（32 MB flash／32 MB PSRAM、RMII IP101、100 Mbps full）
- firmware：`--tests --tests-ids=0,2`（`fw=0f239af-dirty`、`idf=v6.1.1`）
- 主機：macOS（`10.10.1.31`，**Wi-Fi** 連同一個 LAN）→ 絕對速率受 Wi-Fi 限制，
  但同一時段 A/B 比較仍然有效；RTT 3.8–95 ms 波動大，所以每格取 3–5 次中位。
- 工具：`modules/lab/net_rx_lab/net_rx_lab.py`（runtime 上傳 `system.json` → reboot → `0xF040`）

---

## 1. 先修正一個一直計錯的數

`nc_net_lines.c` 對每條 managed line 做**兩份**配置：

```c
size_t bytes = l->rx.slot_size * l->rx.slots;      // slot FIFO（nc_buf，PSRAM）
if (l->rx.region > bytes) bytes = l->rx.region;    // parser ring（另一份 malloc）
...
nc4_bus_cfg_t bc = { .rx_region = ln->rx_region,   // ← 呢份係 ring
                     .rx_ring_size = l->rx.slot_size,
                     .rx_slots = l->rx.slots };    // ← 呢份係 slots
```

所以一條 TCP line 的總量是：

```text
ring  = max(rx.region, rx.slot_size × rx.slots)
slots = rx.slot_size × rx.slots
total = ring + slots
```

| kind（預設） | slot FIFO | ring | **實際 total** | 舊文件寫的 |
|---|---:|---:|---:|---:|
| TCP | 2×8,205 = 16,410 | 16,410 | **32,820** | 「16,410」 |
| UDP | 1×8,205 = 8,205 | 8,205 | **16,410** | 「8,205」 |
| WS（kind=ws） | 2×16,384 = 32,768 | 32,768 | **65,536** | 「32,768」 |
| CDC／USJ | 4×256 = 1,024 | 4,128 | **5,152** | 「4,128」 |

S3-Matrix 有三條已啟用 TCP（一條 port 80 係 HTTP，唔建 bus）＋一條 UDP：
`32,820 + 32,820 + 16,410 = 82,050 B`，全部落在 internal（無 PSRAM 板）——
這就是「S3 爆炸」的來源，唔是 8K 這個數字本身。

---

## 2. ring 為何要 ≥ 一幀＋一個 chunk

`nc4_parser_feed()` 的順序是「**先檢查空間、寫入，然後才解析**」：

```c
if (nc_buf_space(parser->ring) < len) { 丟棄 pending; return NO_MEM; }
nc_buf_write(parser->ring, data, len);
for (;;) { ... 解析完整幀 ... }
```

所以環內最多會同時存在「未完成幀 + 下一個 chunk」。對 8,192 payload（幀 8,205）：
最少要 `8,205 + slot_size`。實測（8,000 payload、幀 8,013）：

| ring | slot | 結果 |
|---:|---:|---|
| 8,205 | 8,205 | 掉 **363/500**（97% 的幀根本組不起來） |
| 8,230 | 4,115 | 掉 **458/500** |
| 9,229 | 1,024 | **0 掉幀**（剛好 ≥ 8,205+1,024） |
| 8,717 | 512 | **0 掉幀** |
| 16,410 | 8,205 | **0 掉幀**（預設） |

**結論：`region` 不可以只是「一幀」；要 `max_frame + slot_size`。**
舊文件「TCP 最少 2 slots」的講法，在 2026-11-16 的 PUSH net-line 路徑已經不準——
真正限制是 ring 容量，不是 slot 數（見 §3）。

---

## 3. 量測：8K 幀（payload 8,000、500 幀、3–5 reps 中位）

| 設定（region／slot×slots） | ring | total | 中位 MB/s | 掉幀 |
|---|---:|---:|---:|---:|
| **預設 16,410／8,205×2** | 16,410 | **32,820** | **4.48–5.12** | 0 |
| 16,410／8,205×1 | 16,410 | 24,615 | 3.86–3.94 | 0 |
| 16,410／4,115×2 | 16,410 | 24,640 | 3.90–3.99 | 0 |
| 12,320／4,115×2 | 12,320 | 20,550 | 3.87–4.25 | 0 |
| 10,253／2,048×4 | 10,253 | 18,445 | 3.86 | 0 |
| 10,253／2,048×2 | 10,253 | 14,349 | 2.82–2.96 | 0 |
| 9,229／1,024×1 | 9,229 | 10,253 | 0.91 | 0 |
| 8,717／512×1 | 8,717 | 9,229 | 0.48 | 0 |

- 預設（32,820）＝ **4.5–5.1 MB/s**，同 2026-11-15 的 5.5 MB/s 同級
  （今次主機走 Wi-Fi、RTT 較差）。
- **−37% 記憶體（20.5 KB）＝ −13% 速度**；再細（14.3 KB）＝ −35%；10 KB 級＝ −80%。
- `1×8,205 + ring 16,410` **零掉幀**，只慢 ~14%——推翻了舊文件「1 slot 必掉 493/500」。
  那時是舊 PULL driver；現在的 net line 是 PUSH＋TCP 反壓，1 slot 不會丟，只會排隊。

## 4. 量測：4K 幀（payload 4,000、1,000 幀、3 reps 中位）

| 設定（region／slot×slots） | ring | total | 中位 MB/s | 掉幀 |
|---|---:|---:|---:|---:|
| 預設 16,410／8,205×2 | 16,410 | 32,820 | **5.03** | 0 |
| 8,224／4,115×2 | 8,230 | 16,460 | 3.97（−21%） | 0 |
| 8,224／4,115×1 | 8,224 | 12,339 | 2.96（−41%） | 0 |
| 6,157／2,048×2 | 6,157 | 10,253 | 2.79（−45%） | 0 |

即使是 4K 幀，slot 縮到 4,115 仍然慢 21%——因為每個 slot 都付一次
「recv → commit → kick → decode 醒」的固定成本，slot 越小、每 MB 付越多次。
**slot_size 才是速度槓桿，不是 ring。**

---

## 5. 咁「最少」是多少？

分三種「夠用」的定義：

| 目標 | 每條 TCP line | 相對預設 | 實測 |
|---|---:|---:|---|
| **不掉速**（±5% 內） | 32,820（預設） | 100% | 4.5–5.1 MB/s |
| **可接受慢 13%**（8K 幀） | 20,550（region 12,320、4,115×2） | 63% | 3.9 MB/s |
| **只收 4K 幀、可慢 20%** | 16,460（region 8,230、4,115×2） | 50% | 4.0 MB/s |
| **極限貼身**（唔建議） | 9–10 KB | 30% | 0.5–0.9 MB/s |

**建議：**
1. **先關掉沒用的 link**（`links[].enable=0`）——零速度代價。S3-Matrix 預設開了三條 TCP
   ＋一條 UDP，如果只用 6000，關掉 8080／6001 即省 `32,820 + 16,410 = 49,230 B`。
   這是 S3 最有效的第一步，比調 buffer 好。
2. 仍然要 8K 幀、又要省：用 `region 12,320、slot_size 4,115、slots 2`（20,550，−37% 記憶體、
   −13% 速度）。**不要**再往下——14 KB 以下開始明顯慢。
3. 只收 4K（FILE chunk）：`region 8,230、slot_size 4,115、slots 2`（16,460，−20% 速度）。
4. **真正要「又細又快」要改架構**：frame-aligned 零複製（每個 slot 一整幀、parser 直接
   解析 slot、不要 ring）。`system.json` 的註解已經寫了 `rx.mode: push_frame`，但
   **code 未 parse 呢個欄位**；legacy TCP bus 有 `frame_aligned`，net line 未接。
   做好之後每條 8K line 可以只佔 ~8.2 KB（slot），係現時的 1/4。

---

## 6. 重現

```bash
# 建 P4 tests（0xF040 在 test ID 2；以前 P4 的 --tests 建置係壞的，見 §7）
IDF_PATH=$HOME/esp/esp-idf python3 make.py build ESP32-P4-ETH \
    --project ESP32-P4-ETH --tests --tests-ids=0,2

# 預設（32,820）
python3 modules/lab/net_rx_lab/net_rx_lab.py --host 10.10.1.33 status net
python3 modules/lab/net_rx_lab/net_rx_lab.py --host 10.10.1.33 bench --payload 8000 --count 500

# 20.5 KB 版本（reboot 後生效）
python3 modules/lab/net_rx_lab/net_rx_lab.py --host 10.10.1.33 set-rx \
    --region 12320 --slot 4115 --slots 2 --chunk 4115
python3 modules/lab/net_rx_lab/net_rx_lab.py --host 10.10.1.33 reboot
python3 modules/lab/net_rx_lab/net_rx_lab.py --host 10.10.1.33 sweep --payload 8000 --count 500 --reps 3
```

原始數據：`modules/lab/net_rx_lab/out/sweep-2026*.json`。

---

## 7. 量測路上撞到的三件事（已修，見 status §7.557）

1. **P4 的 `--tests` 建置根本 build 唔到**：plugin 無條件 `REQUIRES
   espressif__wasm-micro-runtime`，但依賴只喺 S3 fetch。加非 S3 stub 之後
   P4/C3 的 tests 映像才 build 得成（0xF040 才有）。
2. **`make.py` 冇 `--tests-ids`**：所有 `NC_TEST_ALLOW_N=0`，0xF040 被編走。
   已加 `--tests-ids`（build／flash 都帶）。
3. **廣播查詢會被 DROP**（2026-12-01 政策）：`0xF040`／STATUS 要用 unicast
   `<cID>`；用 `0xFFFF` 會「冇回覆」但其實裝置正常。

---

## 8. 追加調查（2026-12-04 下午）：為何不是 7 MB/s？

用家問：「同樣測試以前跑得到 7 MB/s，緩衝也是 8K，為什麼現在慢？」

### 8.1 7 MB/s 是舊 MPY firmware 的數字，不是 C 版

| firmware | 路徑 | 實測 |
|---|---|---:|
| mp_Net-Core（MicroPython，舊） | NC4 fast pack 上載 16K | **7.37 MB/s**（net-test-matrix §3） |
| esp_Net-Core（C） | NC4 單向 8K | **5.55 MB/s**（net-test-matrix §4.2） |
| esp_Net-Core（C，今次 Wi-Fi 主機） | 0xF040 8K | 4.5–5.1 MB/s |

C 版的文件上限一直是 ~5.5，不是 7。今次 4.5–5.1 與 5.5 的差，主要是主機走 Wi-Fi：
RTT p50 4.84 ms、p90 38.9 ms、p95 57.8 ms（200 包），65,535 B window 在 p90 只剩 1.6 MB/s。

### 8.2 C 版為何天生比 MPY 慢：同一個 core 做 recv＋decode

- **MPY**：RX task（core 1）只做 `recv → hub`；decode task（core 0）由 hub 取 →
  兩粒核分擔，hub 係零複製（8 KB/線就夠）。
- **C（net line）**：`tcp_task` 釘在 `ln->core`（= decode0 的 core 0），同一個 core
  做 `recv → slot → copy 入 parser ring → parse → dispatch`。bus 契約要求 producer
  同 decode 同核（kick 係同核 notify），所以唔係設定問題，係架構取捨。

實測 bus 內部：`us_per_frame ≈ 880 µs`（8 KB slot）、`kick_us ≈ 245 µs`、
`slot_full` 一直增加 → decode 係瓶頸；parse 本身 ~9 MB/s，但同核 recv 之後
end-to-end 只有 ~5.4 MB/s。4 slots（32.8 KB ring＋32.8 KB slots）試過，只有
5.2–5.4，證明唔係 in-flight 唔夠。

**所以：8K 在 MPY 夠用，是因為零複製＋雙核；C 版要 32.8 KB 是同一件事的兩面。**
真正要追回 7 MB/s，要嘛：
1. frame-aligned 零複製（slot 一整幀、直接 parse、唔要 ring），或
2. RX／decode 分核（跨核 queue，等於回到 hub 模型）。

兩者都係架構改動，不是調 config。

### 8.3 量測路上撞到的陷阱：rawbench 會令所有 TCP server 死

為隔離網絡，我們把 `network.json` 加 `"rawbench": 1` 再 reboot。P4-ETH 本身有
4 條 net line（HTTP:80、TCP:6000、WS:8080、UDP:6001），rawbench 再開 4 個
listen socket（5000/5003/5001/5002）＝ 8 個 listener，而 `CONFIG_LWIP_MAX_SOCKETS=10`；
accept 一滿，**所有** TCP server 都變成「accept 後即刻 reset」（HTTP／NC4 一樣），
ping 仍然正常，極難察覺。

- 恢復：清 NVS（0x9000）＋FAT header（0x820000 前 64 KB）→ 重開機自動重新
  seed 預設 config（`provisioned` 清空 → format／seed），約 10 s 後恢復。
- 教訓：P4 這種多 line 的板，**唔好開 rawbench**；要開就先減 line 或把
  `MAX_SOCKETS` 提高（今次未改）。

---

## 9. 查回原始測試方法：7.37 MB/s 唔係裝置解碼數字

用家問「當初測試怎樣做，沒有差那麼多」。查 `mp_Net-Core` 原始碼與文件後，7.37 的來源如下：

| 項目 | 7.37 那次 | 今次 C 版 |
|---|---|---|
| 工具 | `test/protocol/bench_net.py`（PC 端） | `0xF040`（裝置端） |
| 計時位置 | **PC**：`time.ticks_ms()` 包住 pack＋send loop | **裝置**：第一幀到最後一幀 `esp_timer` |
| MB/s 定義 | payload bytes ÷ **主機**時間 | 裝置收到的 payload bytes ÷ 裝置時間 |
| 封裝 | 「快版 pack」＝主機 `pack_into_fast`（預分配 buffer、免拼接） | 主機 Python `pack()`（每次拼接） |
| 指令 | 虛擬 `0x18F0`，**冇註冊 handler**（裝置 parse 完即丟） | `0xF040` 真 handler（記 seq／bytes） |
| Frame payload | 7.37 在 **16K**（超過生產 `MAX_PAYLOAD=8192`；文件自標 64 幀不可信） | 8,000（生產上限內） |
| 幀數 | 16K 只 64 幀 | 500 幀 × 3–5 reps |

三個關鍵事實（都寫在 MPY 文件裡）：

1. 文件自己寫「**慢版 pack 的 74.7% 瓶頸在主機 packing**」——即係呢個測試量的是
   PC 送得幾快，唔係裝置收得幾快。
2. `0x18F0` **不註冊到任何 dispatcher**（`bench_net.py` 註解原文），裝置只 parse、丟棄；
   生產 decode 路徑不是這樣。
3. 同一份文件的**權威裝置解碼數字**是 `bench_decode`：**3.13 MB/s @8K**（單線程
   StreamParser）；changelog 的 `pop_frame` 零拷貝優化後 **4.00 MB/s**。

**所以比較應該係：**

| | 裝置解碼（8K） |
|---|---:|
| MPY 生產（2026-08） | 3.13 MB/s |
| MPY `pop_frame` 後 | 4.00 MB/s |
| **C 版 0xF040（今次）** | **5.4–5.55 MB/s** |

C 版其實**快過** MPY 的生產解碼 30–70%。7.37 是主機送速＋parse-only＋16K 的混合產物，
唔可以當成「裝置曾經有 7」。

### 9.1 今日再驗：同一種「主機計時」方法

用 C 版、主機 `sendall` 迴圈、payload 8,000、500 幀：

| 路徑 | 主機送速 |
|---|---:|
| 未註冊 cmd（parse-only，最接近 0x18F0） | 4.63 MB/s |
| `0xF040` 真 handler | 4.96 MB/s |

即係即使照 MPY 的方法量，今日都只有 ~5——因為 RTT/window 限制（見 §8），
唔係 C 版比 MPY 慢。

**要拿到乾淨的「有線」上限**，主機要插 Ethernet（Mac 的 en7）去同一個 switch；
到時再跑同一組測試，就可以一次過分清「網絡」同「裝置」。

---

## 10. 追回 9 MB：raw TCP 雙 stream 重現（2026-12-04 晚）

用家堅持「9 MB 跑得到」，文件 §5 的 9.221／9.545 是 **raw-only 雙 stream**。照做之後重現：

**設定**：system.json 只留 `eth_tcp1`（6000）＋`uart0`，關 80／8080／6001；
network.json `rawbench=1`（raw-only，避免 MAX_SOCKETS 陷阱）。
工具：`tools/raw_tcp_dual.py --total 8388608 --chunk 4096`，同一時段 5 次：

| Run | Upload | Download |
|---|---:|---:|
| 1 | 10.294 | 9.293 |
| 2 | 10.312 | 10.051 |
| 3 | 10.275 | 9.326 |
| 4 | 10.043 | 9.721 |
| 5 | 9.974 | 10.111 |
| **中位** | **10.28** | **9.72** |

比文件的 9.221／9.545 更高。**用家的記憶是對的**：9–10 MB 係真，
但係 **raw TCP**（繞過 NC4 緩衝），唔係 NC4 協議吞吐。

同一刻（網絡好）NC4 8K：**5.73–5.80 MB/s**（文件 5.55）。
之前同日較早量到 8.0（raw）／4.5–5.1（NC4）係網絡擁塞，唔係裝置或緩衝。

### 10.1 網絡好時重跑緩衝比較

| 設定（region／slot×slots） | total | MB/s | 相對預設 |
|---|---:|---:|---:|
| 預設 16,410／8,205×2 | 32,820 | **5.82** | 100% |
| 16,410／8,205×1 | 24,615 | 4.78 | −18% |
| 12,320／4,115×2 | 20,550 | 4.83 | −17% |

排序同之前一致：預設最快；省 33–37% 記憶體要付 ~17–18% 速度。
（之前 4.5–5.1 的絕對值係擁塞時量的，偏低；相對排序不變。）

### 10.2 教訓

- **同一天不同時段可以差 25%**（raw 8.0 → 10.3）；A/B 一定要同一時段交錯跑，
  或者至少同一輪內交替 config。
- raw 9–10 MB 只證明網絡／raw path；NC4 上限仍是 ~5.8（parser＋同核）。
- rawbench 一定要 raw-only config（只留 6000），否則 4 條 line＋4 個 raw listener
  會撞 `MAX_SOCKETS=10`，全部 TCP reset（見 §8.3）。

---

## 11. A/B/A 緩衝矩陣（2026-12-04 晚）——「實際需求」量化

方法：每個變數前後各量一次**預設**（A/B/A），用前後兩次預設平均做基準；
payload 8,000、300–500 幀、3 reps 中位。這樣同日網絡漂移（可達 25%）不會被當成
緩衝效應。

| 設定（region／slot×slots） | ring | total | 相對預設 | 掉幀 |
|---|---:|---:|---:|---:|
| 16,410／8,205×2（預設） | 16,410 | **32,820** | 100% | 0 |
| 24,615／8,205×3 | 24,615 | 49,230 | **104.6%** | 0 |
| 16,440／4,115×4 | 16,440 | 32,920 | 98.5% | 0 |
| 16,410／4,115×2 | 16,410 | 24,640 | 84.5% | 0 |
| 16,410／8,205×1 | 16,410 | 24,615 | 82.2% | 0 |
| 12,320／4,115×2 | 12,320 | 20,550 | 79.2% | 0 |
| 10,253／2,048×2 | 10,253 | 14,349 | 59.5% | 0 |
| 10,253／2,048×1 | 10,253 | 12,301 | 34.2% | 0 |

4K 幀（payload 4,000）：

| 設定 | total | 相對預設（A/B/A 或單次） |
|---|---:|---:|
| 8,224／4,115×2 | 16,460 | ~79%（單次） |
| 8,224／4,115×1 | 12,339 | **58.1%**（A/B/A） |
| 6,157／2,048×2 | 10,253 | ~55%（單次） |

### 11.1 結論

1. **需求是「容量／在途量」，不是「一幀大小」**：8K 同 4K 的曲線都係以 total bytes 為主；
   4K 只是略為好一點（16.5 KB 已 ~79%，8K 要 20.5 KB 才 ~79%）。
2. **滿速的膝點就是預設 32.8 KB**：+50%（3×8,205 → 49 KB）只換 +4.6%；唔值。
3. 同總量下 slot 大小幾乎無影響（4×4,115 32.9 KB＝98.5%）。所以「8K slot」不是必需，
   32 KB 的**總容量**才是。
4. 省記憶體的代價（8K）：24.6 KB −16～18%；20.5 KB −21%；14.3 KB −40%；12.3 KB −66%。
5. S3 這種多 line 的板：**先關沒用的 link**（零代價），真的要用多條才考慮 24.6 KB。

### 11.2 量測中撞到的 wedge（open issue）

兩次（8K 的 1×2,048、4K 的 1×4,115 之後）在切回預設再 bench 時，host `sendall`
timeout，之後**所有** NC4 STATUS 冇回覆（ping 正常、TCP 仍 accept），要 esftool
hard reset 才恢復。共同點都係「1 slot config → 中途斷線 → 切回預設」。

懷疑方向：1 slot 時 client 中途斷線，`nc4_bus_reset`／parser 狀態令 decode 卡住；
或者 decode 在 `nl_send()` 的阻塞 `send()` 上等一個唔再讀的 socket。
未定位，下一步用「1 slot＋中途斷線」重現，並考慮 `nl_send` 改有界非阻塞。

---

## 12. 單核 vs 雙核（2026-12-04 晚）

### 12.1 單 stream：core1 比 core0 快 24–38%

同一條 eth_tcp1，只改 `routes[].out`（`decode0` ↔ `decode1`；tcp_task 會跟 decode 核）。
A/B/A、payload 8,000、500 幀、3 reps：

| 核心 | kbps（中位） | 相對 core0 |
|---|---:|---:|
| core0（預設，decode0） | 4,551 | 100% |
| **core1（decode1）** | **6,272** | **137.8%** |

之後再單獨量：core1 **6.24 MB/s**、core0 **5.03 MB/s**（+24%）。
原因：core0 同時跑 lwIP／ETH／tcpip 及其他任務；core1 幾乎閒置。

**buffer 需求唔會因為多 CPU 而下降**：core1 之下 20.5 KB 版本仍然只有 **74.4%**
（default 6.4 MB/s → 4.76 MB/s）。

### 12.2 雙 stream（兩核同時）：aggregate 7.1 MB/s，只 +14%

兩條 NC4 link：6000→decode1（core1）、6002→decode0（core0）；兩條 stream 同時
各送 500×8,000（合共 8 MB），`0xF040` 的 global 計數器給 aggregate：

| 模式 | 吞吐 |
|---|---:|
| 單 stream core1 | 6.24 MB/s |
| 單 stream core0 | 5.03 MB/s |
| **雙 stream（core0＋core1）** | **7.08–7.14 MB/s** |
| raw 雙 stream（對照） | 10.28／9.72 MB/s |

雙核 NC4 **唔會線性加倍**（+14%），shared 瓶頸係 lwIP／ETH／parse；
raw 可以到 10+，所以 NC4 的 parser＋同核 pipeline 仍然係主限制。

### 12.3 建議

1. **單 stream 放 core1**（最少載入的核）：P4 實測 +24–38%，零記憶體代價。
   S3 同樣可以（core0 跑 WiFi/lwIP、core1 跑 pixel，要睇實際負載）。
2. 唔好期望「雙核 = 雙倍」；多 stream 的 aggregate 只 +14%。
3. buffer 仍然要 ~32 KB／line；核心選擇同 buffer 需求係兩個獨立軸。

---

## 13. core1 之下的緩衝曲線與「甜蜜點」（2026-12-04 晚）

同 §11 一樣 A/B/A，但整條線（基準＋變數）都放 core1（`routes[].out=decode1`）。

### 13.1 8K 幀（payload 8,000）

| 設定 | total | 相對 core1 預設 | 代表值（base ~6.2 MB/s） |
|---|---:|---:|---:|
| 預設 8,205×2 | 32,820 | 100% | 6.2 |
| 4,115×4（ring 16,440） | 32,920 | 99.5% | 6.2 |
| 8,205×3（ring 24,615） | 49,230 | 105.2% | 6.5 |
| 4,115×2（ring 16,410） | 24,640 | 86.2% | 5.3 |
| 4,115×2（ring 12,320） | 20,550 | 84.1% | 5.2 |
| 2,048×2（ring 10,253） | 14,349 | 50.9% | 3.2 |

### 13.2 4K 幀（payload 4,000）

| 設定 | total | 相對 core1 預設 |
|---|---:|---:|
| 4,115×2（ring 8,224） | 16,460 | 75.5% |
| 2,048×2（ring 6,157） | 10,253 | 50.7% |

### 13.3 甜蜜點結論

- **要「跑滿」core1 的 ~6.2 MB/s：32.8 KB／line**（4×4,115 同 2×8,205 一樣，99.5%）。
- **只要 ~5 MB/s：20.5–24.6 KB 就夠**（84–86% → 5.2–5.3 MB/s），比預設省 25–37%。
  這就是「解碼只有 5 MB/s，緩衝不用 32.8 KB」的答案：**係，但要搬到 core1 才成立**；
  留在 core0 的 20.5 KB 只有 79% × 4.6 ≈ 3.6 MB/s，未夠 5。
- **低過 16 KB 係懸崖**（14.3 KB＝51%，10.3 KB＝51%）：唔好再落。
- 4K 幀沒有額外好處：16.5 KB 只有 75.5%，反而 8K 的 20.5 KB 有 84%
  → 再次證明需求係「總容量」，不是「每格大小」。

### 13.4 建議配置（P4 / S3）

| 目標 | 核心 | region | slot×slots | total |
|---|---|---|---:|---:|
| 跑滿（6+ MB/s） | core1 | 16,410 | 8,205×2 | 32,820 |
| 夠 5 MB/s、省 37% | core1 | 12,320 | 4,115×2 | 20,550 |
| 夠 5.3、留少少餘裕 | core1 | 16,410 | 4,115×2 | 24,640 |
| 唔建議 | — | — | ≤16 KB | ≤16,460 |

---

## 14. 完整數據表：NC4 最高幾多、幾多緩衝先養得起（2026-12-04 晚）

### 14.1 NC4 單 stream 上限（core1、8,000 B、10 reps 同一 session）

| 設定 | total | p50 MB/s | max MB/s | 相對最高 |
|---|---:|---:|---:|---:|
| 2×8,205（預設） | 32,820 | 6.27 | 6.46 | 91% |
| 2×4,115 | 24,640 | 5.10 | 5.29 | 74% |
| **3×8,205** | 49,230 | **6.66** | 6.77 | **97%** |
| **4×8,205** | 65,640 | **6.79** | **6.90** | **100%** |
| 5×8,205（A/B/A） | 82,050 | — | 94.3%* | 回落 |
| 6×8,205（A/B/A） | 98,460 | — | 90.6%* | 回落 |

\* 5／6 slots 用 A/B/A 相對值；絕對值受網絡影響，但明顯低過 4 slots → **唔好超過 4 格**。

### 14.2 其他緩衝點（A/B/A，core1）

| 設定 | total | 相對 core1 預設 |
|---|---:|---:|
| 4×4,115 | 32,920 | 99.5% |
| 2×4,115（ring 16,410） | 24,640 | 86.2% |
| 2×4,115（ring 12,320） | 20,550 | 84.1% |
| 2×2,048 | 14,349 | 50.9% |
| 4K：2×4,115 | 16,460 | 75.5% |
| 4K：2×2,048 | 10,253 | 50.7% |

### 14.3 core0（預設路徑）對照

| 設定 | total | 速度 |
|---|---:|---:|
| 2×8,205 | 32,820 | **4.4–5.0 MB/s**（中位 ~4.6） |
| 1×8,205（ring 16,410） | 24,615 | 82.2% |
| 2×4,115（ring 12,320） | 20,550 | 79.2% |
| 2×2,048 | 14,349 | 59.5% |

### 14.4 對照：raw TCP（繞過 NC4）

| 模式 | MB/s |
|---|---:|
| raw 單 stream（4K cap） | 7.5（upload）／6.9（download） |
| raw 雙 stream | **10.28／9.72** |

### 14.5 結論（直接回答）

- **NC4 單 stream 最高 ≈ 6.8–6.9 MB/s**（core1＋4×8,205，10 reps p50 6.79、max 6.90）。
  係 raw 10.3 的 ~67%；差距係 parser＋同核 pipeline。
- **「剛好養起最高速」的緩衝：49.2 KB（3×8,205）＝ 97%**；要 100% 就 65.6 KB（4×8,205）。
- **效率膝點：32.8 KB（2×8,205）＝ 91%**，即係預設已經好接近最高，
  再加 1 倍記憶體只多 9%。
- **只要 5 MB/s：24.6 KB（2×4,115）＝ 5.10**；20.5 KB ≈ 5.2（84%）。
- 低過 16 KB 懸崖（14.3 KB＝51%）；5 格以上回落。

---

## 15. PSRAM vs SRAM 放哪？（2026-12-04 晚）

用家問：內部 RAM 只剩 ~51 KB，32 KB 的緩衝會不會太多？放 PSRAM 會掉多少？

方法：同一 rx 設定，A/B/A 比 `mem=psram` vs `mem=sram`（core1、8K、5 reps 中位）：

| 設定 | PSRAM | SRAM | SRAM 相對 |
|---|---:|---:|---:|
| 預設 32.8 KB | 6,265 kbps | 6,294 kbps | **+0.5%** |
| 24.6 KB（2×4,115） | 5,004 kbps | 4,807 kbps | **−3.9%**（噪音內） |

**結論：放 PSRAM 冇速度代價（±4% 內）。** 同 2026-11-15 的 PSRAM vs SRAM 結果一致。

### 15.1 實際擺位（heap 差額驗證）

| 設定 | h_int | h_ps |
|---|---:|---:|
| 基準（預設 32.8 KB） | 236,991 | 33,446,788 |
| 4×8,205 `mem=psram` | 221,503 | 33,405,504 |
| 4×8,205 `mem=sram` | 154,867 | 33,472,124 |

`mem=sram` 相對 `psram`：**h_int −66,636、h_ps +66,620** → 成 65.6 KB 真係搬去 internal。
`mem=psram` 就留在 PSRAM（`mem=auto` 預設已經係 PSRAM）。

### 15.2 順手修好一個誤導性標籤

`nc4_parser_create_in()` 以前無論 region 實際在哪，都用 `nc_buf_at(..., NC_BUF_SRAM, ...)`
登記 → `status mem` 顯示 `eth_tcp1.rx where=S`，令人以為 32 KB 佔 internal。
2026-12-04 改為用 `esp_ptr_external_ram(region)` 判斷：

```
before: eth_tcp1.rx where=S（其實在 PSRAM）
after : eth_tcp1.rx where=P（真話）
```

### 15.3 對「只剩 51 KB」的建議

- NC4 的 rx region＋slots **預設已經在 PSRAM**（`mem=auto`）；32.8 KB 唔會食 internal。
- 想再省 PSRAM：20.5–24.6 KB 仍有 ~5.0–5.2 MB/s（core1）。
- internal 只留 chunk／descriptor 等細項；大塊全部 PSRAM。51 KB 的 internal 留給
  WiFi／lwIP／任務 stack 更實際。

---

## 16. PSRAM 大把：加大 slot／slot_size 的極限（2026-12-04 晚）

既然 PSRAM 充裕，試「用多啲但用得其所」：除咗加 slot 數，仲加大 `slot_size`
（一個 slot 可以裝 >1 幀，減少 push／kick）。**實際 total 永遠是
`ring + slots`，而 `ring = max(region, slot×slots)`**（config 寫細都會被拉大）。

| 設定 | ring | total | p50（10 reps） | max |
|---|---:|---:|---:|---:|
| 2×12,288（region 24,576） | 24,576 | **49,152** | **6.71 MB/s** | 7.03 |
| 4×8,205（region 32,820） | 32,820 | 65,640 | 6.62 | 6.99 |
| 2×16,384（region 32,768） | 32,768 | 65,536 | 6.64 | 6.97 |
| 3×16,384 | 49,152 | 98,304 | 6.16（回落） | 6.50 |

- A/B/A 直接比：**48 KB（2×12,288）＝ 65.6 KB（4×8,205）的 99.2%** → 同級。
- 12,288 slot 的 `avg_b` = 9,759（一個 push 平均載 ~1.2 幀），`max_read` 12,288。
- **超過 ~65 KB 反而慢**（3×16,384 98 KB＝6.16）；5／6×8,205 亦回落。
  所以「多」有用到一個點，唔係越多越好。

### 16.1 結論（PSRAM 充裕版）

| 目標 | 核心 | 設定 | total |
|---|---|---|---:|
| **跑滿 ~7 MB/s** | core1 | 12,288×2（region 24,576） | **48 KB** |
| 跑滿（保守／整齊） | core1 | 8,205×4（region 32,820） | 65.6 KB |
| 夠 5 MB/s | core1 | 4,115×2（region 16,410） | 24.6 KB |
| 唔好 | — | ≥98 KB 或 5 格以上 | 回落 |

---

## 17. 三個協議 TCP／WS／UDP 的最終結果（2026-12-04 晚）

| 協議 | 有冇測 | 預設 total | 實測 | 建議 |
|---|---|---:|---|---|
| **TCP** | ✅ 全套（cores／slots／ring／PSRAM） | 32,820 | core0 4.4–5.0；core1 6.2–7.0（48 KB） | **core1＋48 KB（2×12,288、region 24,576）→ ~7 MB/s** |
| **WS** | ✅ 預設＋core1/48 KB | 32,820* | 預設 4.94–5.07；core1/48 KB 4.71–4.79 | **保持預設 32.8 KB**（加大／搬核冇幫助） |
| **UDP** | ✅ paced（blast 必掉） | 16,410 | 1,000 B／2 ms 零掉（0.31 MB/s）；1 ms 掉 6–9%；8 KB datagram **0 幀** | **保持預設**；只做細命令，bulk 用 TCP |

\* P4 的 8080 係 `eth_tcp` kind（WS service），所以係 8,205 slots；如果 project 用
`kind=ws`，預設會係 2×16,384＋ring 32,768＝65,536（今次未單獨量）。

### 17.1 要點

- **WS 唔受緩衝／核心影響**：加大到 48 KB、搬 core1 都係 4.7–4.8，反而預設 core0 5.0
  → WS 的固定成本（framing／unmask／單訊息）係主因；保持預設就得。
- **UDP 加大 slots 都救唔到**：8 slots（131 KB）之下 1 ms 仍然掉 66/1000；
  UDP 冇反壓，係處理速度＋丟棄設計，不是緩衝問題。
- **UDP 8 KB datagram 直接 0 幀**：IP 分片失敗（MTU 1,500）；UDP payload 要 ≤ ~1,400 B。
- TCP 係唯一值得加大／搬核的協議（48 KB、core1 → ~7 MB/s）。

### 17.2 最終建議配置

| 協議 | 核心 | region | slot×slots | total | 實測（§18） |
|---|---|---|---:|---:|---:|
| TCP（要極速） | core1 | 24,576 | 12,288×2 | 48 KB | 6.58 p50／6.66 max |
| TCP（夠 5 MB/s） | core1 | 16,410 | 4,115×2 | 24.6 KB | 5.10 p50（10 reps） |
| WS | core0（預設） | 16,410 | 8,205×2 | 32.8 KB | 3.86–5.00（3 次） |
| UDP | core0（預設） | 8,205 | 8,205×1 | 16.4 KB | 0.32 MB/s（2 ms 零掉） |

---

## 18. 最終實測（2026-12-04 晚，同一時段）＋PSRAM 真實性驗證

### 18.1 真 PSRAM 驗證（實際指標，不是標籤）

`status mem` 的 buffer 表加 `addr` 之後（`nc_buf_stats_json`）：

| buffer | where | addr |
|---|---|---|
| eth_tcp1.rx（48 KB 版） | P | `0x48007034` |
| eth_tcp1.slots（12,288×2） | P | `0x4800d080` |
| eth_tcp2.rx（WS） | P | `0x4800f2a0` |
| eth_udp0.rx（UDP） | P | `0x480174e0` |
| uart.rx／tcp.rx／nctx | S | `0x4ff6xxxx` |

P4 的 PSRAM 在 `0x48xxxxxx`、internal 在 `0x4ffxxxxx`。三條網絡線的 rx／slots
**全部真係 PSRAM**，唔係標籤。

### 18.2 同一時段實測（唔用推算）

| 設定 | reps | p50 | max | min | 掉幀 |
|---|---:|---:|---:|---:|---:|
| TCP core0 預設 32.8 KB | 10×500 幀 | **4.52 MB/s** | 5.04 | 4.05 | 0 |
| TCP core1 48 KB（2×12,288） | 10×500 幀 | **6.58 MB/s** | 6.66 | 5.70 | 0 |
| WS 8080（預設，core0） | 3×200 幀 | 3.87／3.87／5.00 | — | — | 0 |
| UDP 1 KB、1 ms | 2×1,000 幀 | 920–938/1,000 | — | — | 62–80 |
| UDP 1 KB、2 ms | 2×1,000 幀 | **1,000/1,000（0.32 MB/s）** | — | — | 0 |

- core1＋48 KB 相對 core0 預設：**+45.6%**（4.52 → 6.58 MB/s，同一時段）。
- WS 三次 3.86／3.87／5.00，全部 0 掉幀；波動係網絡，唔係協定。
- UDP 2 ms 穩定零掉；1 ms 掉 6–8%；8 KB datagram 0 幀（分片失敗）。

---

## 19. 有線（ETH）同無線（WiFi）係唔係完全分開？

### 19.1 Config／route：係，逐條 link 分開註冊

- `system.json` 每條 line 一個 entry：`kind`（`eth_tcp`／`wifi_tcp`）、`index`、`port`、
  `enable`、`rx`、`mem`。名字由 kind+index 生成（`eth_tcp1`／`wifi_tcp1`）。
- `routes[]` 逐條 line 名對應 `decodeN`；兩邊各自一列，互不影響。
- 實際 project：
  - P4-ETH：`eth_tcp0/1/2`、`eth_udp0`（冇 wifi line）。
  - S3-Matrix：`wifi_tcp0/1/2`、`wifi_udp0`（冇 eth line）。

### 19.2 緩衝：逐條 line 各自配，唔共享

- `nc_net_lines_start()` 對每條 line 各自 `line_alloc()` 一份 rx region ＋
  `nc_buf_create()` 一份 slots；`total = max(region, slot×slots) + slots`（§1）。
- 冇「ETH 一份、WiFi 共享」這回事；每條線獨立。
- 但**同一個 PSRAM heap**、**同一組 decoder（decode0/1）** 係共享的；
  config 亦冇 per-interface 的總量上限。
- `enable=0` 或 route 冇指向 → 該 line 直接跳過，唔配緩衝（`nc_net_lines.c:764`）。
- `CONFIG_NETCORE_WIFI=n` 的 build：wifi line 直接跳過（否則 bind 會 assert）；
  ETH 同理，`hardware.json` 的 `ETH.enable=0` 就跳過。

### 19.3 Interface 的一個已知限制

兩邊 socket 都 bind `INADDR_ANY`；**同一個 port 同時開在 ETH 同 WiFi 时，唔可以可靠分開**
（見 `network-architecture-audit.md` §6）。唔同 port／唔同 line 名就冇問題。

### 19.4 順手發現：legacy `tcp.rx` 同 net line 重複佔用

- `task_net_declare()` 以前無條件宣告 `tcp.rx`（16,410 B **internal**），
  但 net lines 接管之後，legacy TCP bus 根本冇建立 → 呢 16,410 B 係白佔。
- 已改：`!nc_net_lines_enabled()` 才宣告（2026-12-04）。P4-ETH 應可省 16,410 B internal。
- **未上板驗證**：修改時 P4 已經離線（USB 消失、ping 唔通），build 成功但未 flash。
  下次接返要確認 `status mem` 冇 `tcp.rx`、`h_int` +16,410。
