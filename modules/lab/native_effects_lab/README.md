# native_effects_lab — 已退役的內建示範效果（參考用，唔會編譯）

呢啲係以前放喺 `firmware/components/effects/pixel_effects/` 的 **C 引擎效果**，
2026-11-29 架構檢查後由主線 firmware 移出（見
`docs/03_notes/architecture-audit-2026-11-29.md` §4）：

- `breath`、`zone1` 係示範／測試效果；`ports/*/data` 冇任何引用。
- 資料面的效果全部係 `effects.json` 的 JSON 效果（例如 `breathe`，唔係呢個 C 版）。

**狀態**：只係參考原始碼，唔會 build、唔會入 firmware。
真正的外掛效果應該用 `.nce`（ABI v2：`nc_declare`／`nc_bind`／`nc_init`／`nc_tick`），
等 module-buffer-interface 的「px 由 in region 寫」接線完成之後，
`breath` 會以 `.nce` 形式放返 `modules/effects/breath_effects/`。
