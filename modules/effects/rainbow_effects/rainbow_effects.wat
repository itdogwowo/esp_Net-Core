;; rainbow_effects.wat — 真效果（`.nce`）示範：600 px 彩虹，ABI v2。
;;
;; 為什麼係 600 px：呢支係「外置效果成本」實驗用——同 16×600 的一條 lane 一樣
;; 的輸出量（600 × RGB = 1,800 B），量出來嘅 tick 成本可以直接同原生效果比較。
;; 要改 px：改 OUT_BYTES（= px × 3）、迴圈上界同 HUE_STEP（= 65536 × 256 / px）。
;;
;; v2 版本（2026-12-03）：第一版每顆燈叫 3 次 $tri（wasm→wasm call），實測
;; tick 63–70 ms／600 px（WAMR 直譯 call overhead 太大）→ 呢版把 tri 內聯、
;; hue 用 16.16 定點累加（唔再每顆除 600），目標 < 16 ms budget。
;;
;; export（v2 契約，兩個 kind 同一組）：
;;   nc_declare() -> i32   guest 寫 region 表（+32）並回 region 數
;;   nc_bind()    -> i32   讀 host 填好的 offset（表 +8）
;;   nc_init()    -> i32   0 = OK
;;   nc_tick(seq,time_us) -> i32   每 tick 寫 out region
;;
;; region 表項（16 B）：+0 dir +1 align +2 name_id +4 bytes +8 offset +12 flags
(module
  (memory (export "memory") 1)

  (global $out (mut i32) (i32.const 0))

  ;; ① declare：1 個 OUT region（600 px × RGB = 1,800 B）
  (func (export "nc_declare") (result i32)
    (i32.store8 (i32.const 32) (i32.const 1))       ;; dir = OUT
    (i32.store8 (i32.const 33) (i32.const 0))       ;; align = 0 → 16
    (i32.store16 (i32.const 34) (i32.const 1))      ;; name_id = 1
    (i32.store (i32.const 36) (i32.const 1800))     ;; bytes = 600 × 3
    (i32.const 1))

  ;; ② bind：host 已把 offset 寫入表 +8
  (func (export "nc_bind") (result i32)
    (global.set $out (i32.load (i32.const 40)))
    (i32.const 0))

  (func (export "nc_init") (result i32)
    (i32.const 0))

  ;; 每 tick：hue = 定點累加（65536 = 1 個 hue 單位）；RGB = tri(h), tri(h+85), tri(h+170)
  (func (export "nc_tick") (param $seq i32) (param $t i32) (result i32)
    (local $i i32) (local $o i32) (local $hf i32) (local $hue i32) (local $x i32)
    ;; 時間相位：time_us >> 13 → 每 8.2 ms 加 1（50 fps 一幀 +2.4）
    (local.set $hf (i32.shl
      (i32.and (i32.shr_u (local.get $t) (i32.const 13)) (i32.const 255))
      (i32.const 16)))
    (local.set $i (i32.const 0))
    (block $done
      (loop $loop
        (br_if $done (i32.ge_u (local.get $i) (i32.const 600)))
        ;; hue = (hf >> 16) & 255
        (local.set $hue (i32.and (i32.shr_u (local.get $hf) (i32.const 16))
                                 (i32.const 255)))
        (local.set $o (i32.add (global.get $out)
                               (i32.mul (local.get $i) (i32.const 3))))
        ;; r = tri(hue)
        (local.set $x (local.get $hue))
        (i32.store8 (local.get $o)
          (if (result i32) (i32.lt_u (local.get $x) (i32.const 128))
            (then (i32.mul (local.get $x) (i32.const 2)))
            (else (i32.mul (i32.sub (i32.const 255) (local.get $x)) (i32.const 2)))))
        ;; g = tri(hue+85)
        (local.set $x (i32.and (i32.add (local.get $hue) (i32.const 85))
                               (i32.const 255)))
        (i32.store8 (i32.add (local.get $o) (i32.const 1))
          (if (result i32) (i32.lt_u (local.get $x) (i32.const 128))
            (then (i32.mul (local.get $x) (i32.const 2)))
            (else (i32.mul (i32.sub (i32.const 255) (local.get $x)) (i32.const 2)))))
        ;; b = tri(hue+170)
        (local.set $x (i32.and (i32.add (local.get $hue) (i32.const 170))
                               (i32.const 255)))
        (i32.store8 (i32.add (local.get $o) (i32.const 2))
          (if (result i32) (i32.lt_u (local.get $x) (i32.const 128))
            (then (i32.mul (local.get $x) (i32.const 2)))
            (else (i32.mul (i32.sub (i32.const 255) (local.get $x)) (i32.const 2)))))
        ;; hf += 65536 × 256 / 600 = 27962（round）
        (local.set $hf (i32.add (local.get $hf) (i32.const 27962)))
        (local.set $i (i32.add (local.get $i) (i32.const 1)))
        (br $loop)))
    (i32.const 0)))
