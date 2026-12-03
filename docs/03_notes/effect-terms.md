# 用字：效果（Effect）vs 數值產生器（Value generator）

> **狀態：用字定案提案 v2（2026-12-03）。** 用家：效果由兩部分組成——
> ① 真正接軌、**最終輸出係緩衝**的那個；② 內部算法，好似 `"type":"math_now"`，
> **有輸入、輸出一個數字**。兩個要用唔同字眼分開。
> v2 修正：第二部分**唔一定係波**（可以係雜訊、隨機、常數、查表、包絡…），
> 所以統稱「**數值產生器**」，唔叫「波形函數」；「波形」只留給週期性嘅子類。
>
> 相關：[effect-program-schema.md](effect-program-schema.md)、
> [effect-catalog-params.md](effect-catalog-params.md)、
> [behavior-taxonomy.md](behavior-taxonomy.md) §3。

---

## 1. 一句話

- **效果（Effect）**：最終輸出者。每幀被 tick；擁有輸出、生命週期、參數；
  可以被 mode 選中。輸出可以係**緩衝**（buffer）或者**值流**（value stream）。
- **數值產生器（Value generator）**：純函數。輸入（相位、參數、種子…）→
  **一個 12-bit 值**；冇緩衝、冇生命週期、唔會被 mode 直接選中。
  佢**可能**係一條波（sin／square／pulse），亦可能係雜訊、隨機、常數、LUT、包絡。

`math_now` 係數值產生器，**唔係**效果；`rainbow_effects.nce` 係效果，**唔係**
數值產生器。「波形」只係數值產生器的一個子類。

## 2. 三層結構

```
效果 Effect
├─ 緩衝效果 Buffer effect        → 輸出 px × 通道 的緩衝
│    例：rainbow_effects.nce、firmware/components/effects/ 的內建效果
│
└─ 值流效果 Value-stream effect  → 輸出 px × 1 的值流
     例：effects.json 的 entry（program）
     └─ 產生器程序 Program = 一串「段落」
            └─ 段落 Segment = 一個數值產生器 ＋ end_Time
                 └─ 數值產生器 Value generator：f(相位, 參數, 種子) → 1 個值
                      波形類：math_now（sin）、square_wave_now、pulse_wave、pulse
                      非波形（未來）：noise、random、constant、lut、envelope…
```

## 3. 用字表（以後照這個講）

| 中文 | English | 定義 | 例子 | 唔好叫 |
|---|---|---|---|---|
| **效果** | effect | 最終輸出者；有 tick／params／生命週期 | `rainbow_effects.nce`、Matrix 內建效果 | 演算法、program |
| **緩衝效果** | buffer effect | 效果的一種；輸出 = 像素緩衝 | `.nce`、`nc_effect_*` | plugin（plugin 係載體） |
| **值流效果** | value-stream effect | 效果的一種；輸出 = 每 px 一個值 | `effects.json` 一個 entry | program |
| **產生器程序** | program | 值流效果的內部：一串段落 | `"program":[...]` | 效果 |
| **段落** | segment | program 的一項（產生器＋`end_Time`） | `{"type":"math_now",…}` | step |
| **數值產生器** | value generator | 純函數：輸入 → 一個值 | `math_now`、`noise`、`lut`（未來） | 效果、波形函數 |
| **波形** | wave | 數值產生器的一個**子類**（週期性） | sin／square／pulse／tri | 數值產生器（統稱） |
| **產生器參數** | generator params | 產生器自己的欄位 | `F`、`l_max`、`l_lim`、`phi`、`pulse`、`seed` | 效果參數 |
| **效果參數** | effect params | 效果自己的輸入（mode JSON） | `"params":{"speed":60}` | program 欄位 |
| **值流** | value stream | 每幀 px 個 12-bit 值 | `nc_px_effect_task` 的 `vals` | buffer |
| **緩衝** | buffer／frame buffer | 每 px 的 RGB(W) bytes | `.nce` 的 OUT region | 值流 |

- **播放參數**（`speed`／`spacing`／`offset`／`reverse`）屬於**值流效果**，
  唔係產生器——產生器只有「產生器參數」。
- **`l_max`／`l_lim` 係產生器參數**，唔係效果參數：同一個效果每一段可以唔同。
- **`.nce` 兩種身份**（效果／產生器）怎樣標記、怎樣被引用，見
  [nce-plugin-kinds.md](nce-plugin-kinds.md)。

## 4. 對應到現有 code

| code | 屬於 |
|---|---|
| `firmware/components/effects/nc_effect_*` | 緩衝效果（內建 C） |
| `nc_px_asset_t` ＋ `program` | 值流效果 |
| `nc_px_seg_t` ＋ `nc_px_engine_program_*` | 段落／數值產生器 |
| `nc_mod_*` ＋ `.nce` OUT region | 緩衝效果（外掛） |
| `nc_px_nce_*`（mailbox） | 緩衝效果的交付 |
| mode `map[].effect` | 引用「效果」名（值流或緩衝都可以） |
| `speed`／`spacing`／`offset`／`reverse` | 值流效果的播放參數 |
| `F`／`l_max`／`l_lim`／`phi`／`end_Time`／`pulse` | 產生器參數 |

## 5. 對設計的影響

1. **`.nce` 係緩衝效果**：有自己的效果參數（`speed`／`hue`／`sat`…）；
   內部可以叫數值產生器（bulk fill imports）幫手，但唔一定要。
2. **JSON entry 係值流效果**：`program` 係段落序列；`l_max` 等係產生器參數。
3. **catalog（`status fx`）列「效果」**：每個效果列自己的 params；
   值流效果另外可以列 program（唯讀），但唔會混入 params。
4. **命名紀律**：講 `math_now` 要講「數值產生器」（或「波形類產生器」）；
   講 `.nce`／JSON entry 才叫「效果」。
5. **未來加非波形產生器**（noise／random／lut／constant／envelope）唔使改統稱，
   佢哋都係「數值產生器」，只係 `type` 多幾個值。

## 6. 兩個維度，唔好混

| 維度 | 值 |
|---|---|
| 輸出型態 | 緩衝（buffer）／值流（value stream） |
| 交付方式 | 內建 C／JSON asset／`.nce` 外掛 |

- `rainbow_effects.nce` = 緩衝效果 ＋ `.nce` 交付。
- `rainbow_r`（effects.json）= 值流效果 ＋ JSON 交付。
- Matrix 的 `nc_effect_*` = 緩衝效果 ＋ 內建 C 交付。

## 7. 未決

1. 中文叫「數值產生器」定「值產生器」／「樣本產生器」？
   ——我建議「數值產生器」，英文 value generator；統一簡稱「產生器」。
2. `map[].effect` 個 key 要唔要改名（例如 `source`）？改名要 migration，暫時唔改。
3. 波形類（sin/square/pulse）使唔使喺 catalog／UI 特別標「波形」？
   ——可以加 `kind: "wave"｜"noise"｜"lut"` 做 UI 分組，但唔影響契約。
