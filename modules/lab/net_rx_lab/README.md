# net_rx_lab — P4 有線 NC4 接收緩衝掃描（2026-12-04，一次性）

## 目的

回答「網絡 line 的 8K 緩存到底佔幾多、有線最少可以幾多而不掉速」。
做法：把 `system.json` 的 `links[].rx` 逐個組合寫上裝置（FILE 0x2001–0x2003），
reboot，再用 `0xF040 NETBENCH`（test ID 2）量 frames／bytes／lost／device 時間。

## 前提

- P4-ETH 跑 **`--tests --tests-ids=0,2`** 的 image（`0xF040` 在 network ID）。
  以前 P4 的 `--tests` build 唔到（WAMR 依賴只給 S3），2026-12-04 已加非 S3 stub。
- 板要用 **unicast cid**（例 `0xB8BD`）：2026-12-01 起廣播查詢係 DROP，用 `0xFFFF`
  會「冇回覆」但裝置正常。
- 主機與板同一個 LAN；NC4 TCP 在 port 6000（`eth_tcp1`）。

## 用法

```bash
# 看裝置現況（bus region／slots／stats）
python3 modules/lab/net_rx_lab/net_rx_lab.py --host 10.10.1.33 status net

# 單次量測（500 幀 × 8,000 B payload）
python3 modules/lab/net_rx_lab/net_rx_lab.py --host 10.10.1.33 bench --payload 8000 --count 500

# 改 rx（寫 /config/system.json；reboot 後生效）
python3 modules/lab/net_rx_lab/net_rx_lab.py --host 10.10.1.33 set-rx \
    --region 12320 --slot 4115 --slots 2 --chunk 4115
python3 modules/lab/net_rx_lab/net_rx_lab.py --host 10.10.1.33 reboot

# 一次掃預設組合（每格 reboot；--reps 取中位；結果寫 out/）
python3 modules/lab/net_rx_lab/net_rx_lab.py --host 10.10.1.33 sweep \
    --payload 8000 --count 500 --reps 3
```

`--only "名稱1,名稱2"` 只跑指定組合；名稱見 `cmd_sweep()` 的 `variants`。

## 結果（2026-12-04）

完整表格、設計推導、建議：[`docs/03_notes/net-rx-buffer-2026-12-04.md`](../../../docs/03_notes/net-rx-buffer-2026-12-04.md)；
現況摘要：`docs/00_pm/status.md` §7.557。

一句話：每條 TCP line 實際是 **ring ＋ slots 兩份**（預設 32,820 B，不是 16,410）；
ring 最少要 `max_frame + slot`；20.5 KB 版本慢 13%，再細急速變慢。

## 檔案

- `net_rx_lab.py` — 工具（TCP NC4：status／FILE put／reboot／0xF040 bench／sweep）
- `out/sweep-*.json` — 每次 sweep 的原始數據（payload、count、每格 result＋net before/after）

## 陷阱（2026-12-04 實測）

- **唔好開 `network.json` 的 `rawbench`**：P4-ETH 本身 4 條 net line ＋ rawbench 4 個 listener
  ＝ 8 個，`CONFIG_LWIP_MAX_SOCKETS=10`；accept 一滿，**所有** TCP server（HTTP／NC4／WS）
  都變「accept 後即刻 reset」，ping 仍然正常。要恢復：清 NVS（0x9000）＋FAT 頭 64 KB
  （0x820000）再重開機，約 10 s 自動 format／seed。
- 廣播查詢（ADDR `0xFFFF`）2026-12-01 起係 DROP，工具一定要 unicast `<cID>`。
- `0xF004` 回覆有 **u16 長度前綴**（同 STATUS_RSP 一樣），唔可以直接 `json.loads` 整段。
