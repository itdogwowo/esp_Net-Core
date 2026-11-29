# modules/lab —— 測試／實驗專用（firmware 只放產品）

## 鐵律

`firmware/` 唔可以有任何測試／實驗內容：

- 唔可以有 `components/**/test_*` 目錄（測試指令、測試任務都唔得）；
- 唔可以有 `components/bench/`；
- 唔可以有「只係為量測／示範而存在」的 effect／mode／資產。

測試同實驗一律住呢度：

```
modules/lab/
├── components/     ← C 測試組件（test_action、test_ncm_action、effect_bench…）
├── data/           ← 測試資產（diag 模式、測試 map…）
└── README.md
```

## 建置

| build | 收唔收 lab？ |
|---|---|
| release／production | **唔收**（`NC_ENABLE_TESTS=OFF`，連目錄都唔掃） |
| `make.py build … --tests` | **收** `modules/lab/components`（連 `components/*/test_*` 都唔會再有） |
| `EffectPerf` project | 收 `modules/lab/components/effect_bench` |

## 為什麼

- 本體（firmware）要乾淨：唔編譯、唔 link、唔註冊，連「命名上嘅測試」都唔應該存在。
- 「唔存在」比「靠命名／runtime 開關」可靠；新嘅測試組件放 `modules/lab/components/`，
  唔使改 `firmware/CMakeLists.txt`。
- 用 `tools/lab_gate.sh` 檢查：firmware 一旦出現 `test_*`／`bench/` 就 fail。

## 新測試組件 SOP

1. 喺 `modules/lab/components/<name>/` 開 component（CMakeLists.txt 照舊）。
2. 需要嘅 production 組件用 `REQUIRES`（同以前一樣）。
3. `make.py build … --tests` 會自動收；release 永遠唔會見到。
4. 唔好把測試資料放返 `ports/*/data`（放 `modules/lab/data/`）。
