# 用字：效果（Effect）vs 波形函數（Wave function）

> **狀態：用字定案提案（2026-12-03）。** 用家：效果由兩部分組成——
> ① 真正接軌、**最終輸出係緩衝**的那個；② 內部算法，好似 `"type":"math_now"`，
> **有輸入、輸出一個數字**。兩個要用唔同字眼分開。
>
> 相關：[effect-program-schema.md](effect-program-schema.md)（JSON program 欄位）、
> [effect-catalog-params.md](effect-catalog-params.md)（catalog／params）、
> [behavior-taxonomy.md](behavior-taxonomy.md) §3（三種交付）。

---

## 1. 一句話

- **效果（Effect）**：最終輸出者。每幀被 tick；擁有輸出、生命週期、參數；
  可以由 mode 選中。輸出可以係**緩衝**（buffer）或者**值流**（value stream）。
- **波形函數（Wave function／Generator）**：純函數。輸入（相位、參數）→
  **一個 12-bit 值**；冇緩衝、冇生命週期、唔會被 mode 直接選中。

`math_now` 係波形函數，**唔係**效果；`rainbow_effects.nce` 係效果，**唔係**波形函數。

## 2. 三層結構

```
效果 Effect
├─ 緩衝效果 Buffer effect        → 輸出 px × 通道 的緩衝
│    例：rainbow_effects.nce、firmware/components/effects/ 的內建效果
│
└─ 值流效果 Value-stream effect  → 輸出 px × 1 的值流
     例：effects.json 的 entry（program）
     └─ 波形程序 Program = 一串「段落」
            └─ 波形函數 Wave function：f(相位, 參數) → 1 個值
                 例：math_now、square_wave_now、pulse_wave、pulse、keep、starter
```

## 3. 用字表（以後照這個講）

| 中文 | English | 定義 | 例子 | 唔好叫 |
|---|---|---|---|---|
| **效果** | effect | 最終輸出者；有 tick／params／生命週期 | `rainbow_effects.nce`、Matrix 內建效果 | 演算法、program |
| **緩衝效果** | buffer effect | 效果的一種；輸出 = 像素緩衝 | `.nce`、`nc_effect_*` | plugin（plugin 係載體） |
| **值流效果** | value-stream effect | 效果的一種；輸出 = 每 px 一個值 | `effects.json` 一個 entry | program |
| **波形程序** | program | 值流效果的內部：一串段落 | `"program":[...]` | 效果 |
| **段落** | segment | program 的一項（波形函數＋`end_Time`） | `{"type":"math_now",…}` | step |
| **波形函數** | wave function／generator | 純函數：輸入 → 一個值 | `math_now`、`square_wave_now` | 效果、演算法 |
| **波形參數** | wave params | 波形函數自己的欄位 | `F`、`l_max`、`l_lim`、`phi`、`pulse` | 效果參數 |
| **效果參數** | effect params | 效果自己的輸入（mode JSON） | `"params":{"speed":60}` | program 欄位 |
| **值流** | value stream | 每幀 px 個 12-bit 值 | `nc_px_effect_task` 的 `vals` | buffer |
| **緩衝** | buffer／frame buffer | 每 px 的 RGB(W) bytes | `.nce` 的 OUT region | 值流 |

- **播放參數**（`speed`／`spacing`／`offset`／`reverse`）屬於**值流效果**（JSON entry），
  唔係波形函數——波形函數只有 §3 的「波形參數」。
- **`l_max`／`l_lim` 係波形參數**，唔係效果參數：同一個效果可以每一段唔同。

## 4. 對應到現有 code

| code | 屬於 |
|---|---|
| `firmware/components/effects/nc_effect_*` | 緩衝效果（內建 C） |
| `nc_px_asset_t` ＋ `program` | 值流效果 |
| `nc_px_seg_t` ＋ `nc_px_engine_program_*` | 波形函數／波形程序 |
| `nc_mod_*` ＋ `.nce` OUT region | 緩衝效果（外掛） |
| `nc_px_nce_*`（mailbox） | 緩衝效果的交付 |
| mode `map[].effect` | 引用「效果」名（值流或緩衝都可以） |
| `speed`／`spacing`／`offset`／`reverse` | 值流效果的播放參數 |
| `F`／`l_max`／`l_lim`／`phi`／`end_Time`／`pulse` | 波形函數／段落的波形參數 |

## 5. 對設計的影響

1. **`.nce` 係緩衝效果**：有自己的效果參數（`speed`／`hue`／`sat`…）；
   內部可以叫波形函數（bulk fill imports）幫手，但唔一定要。
2. **JSON entry 係值流效果**：`program` 係波形函數的序列；`l_max` 等係波形參數。
3. **catalog（`status fx`）列「效果」**：每個效果列自己的 params；
   值流效果另外可以列 program（唯讀），但唔會混入 params。
4. **命名紀律**：講 `math_now` 一定講「波形函數」；講 `.nce`／JSON entry 才叫「效果」。
   咁「效果可以好豐富」同「波形函數好快」就唔會再撈亂。

## 6. 兩個維度，唔好混

| 維度 | 值 |
|---|---|
| 輸出型態 | 緩衝（buffer）／值流（value stream） |
| 交付方式 | 內建 C／JSON asset／`.nce` 外掛 |

- `rainbow_effects.nce` = 緩衝效果 ＋ `.nce` 交付。
- `rainbow_r`（effects.json）= 值流效果 ＋ JSON 交付。
- Matrix 的 `nc_effect_*` = 緩衝效果 ＋ 內建 C 交付。
- 兩個維度可以自由組合；講「效果」時如果重要就補一句「緩衝」或「值流」。

## 7. 未決

1. 中文叫「波形函數」定「數值產生器」？（英文 wave function／generator）
   ——我建議「波形函數」，因為佢真係一條隨時間／相位變化的曲線。
2. `map[].effect` 個 key 要唔要改名（例如 `source`）？改名要 migration，暫時唔改。
3. 內建 C 效果（`nc_effect_*`）輸出的係 canonical frame（RGB），都算「緩衝效果」；
   要唔要另外叫「原生效果」？——交付方式已經分得開，唔使再開一個名。
