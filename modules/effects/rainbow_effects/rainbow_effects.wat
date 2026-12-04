;; rainbow_effects.wat — 真效果（`.nce`）：600 px 彩虹，ABI v2。
;;
;; 2026-12-03：加 params block（IN region、name_id 0xFFFF；2026-12-04 改可變長度：
;;   +0 count u8、+1 version u8、+2 slots u16）。slot 0 pixel_n、1 speed、2 reverse、
;;   3 step、4 spacing、5 offset（標準）；host 喺 load 時寫預設、mode 再覆寫。
;;   呢支示範只用 speed（slot 1，8-bit hue step／幀）同 reverse（slot 2，0/1）。
;;
;; 2026-12-04：加 extras schema（OUT region、name_id 0xFFFE）——**模組自述**：
;;   精簡格式（version 1）：+0 count u16、+2 version u16、+4 entry[count] × 9 B
;;   { name_off u16（region 相對）、min u16、max u16、def u16、type u8 }；
;;   名 = NUL-terminated ASCII，排喺表後面。呢支：1 個 extra「hue」（u16、0..4095、def 0）。
;;   host 喺 nc_init 之後讀一次、copy 入 RAM（名→slot 6），之後只寫數值。
;;   tick 內 hue 加落相位：4095 ≈ 一整圈（256 個 8-bit hue step）。
;;
;; region 表（+32，每項 16 B）：+0 dir、+1 align、+2 name_id、+4 bytes、+8 offset
;;   0: OUT  1800 B（600 px × RGB）
;;   1: IN   NC_MOD_PARAMS_REGION_ID = 0xFFFF、16 B（2 + 2×7 slots）
;;   2: OUT  NC_MOD_PARAMS_SCHEMA_ID = 0xFFFE、17 B（4 + 9 + "hue\0"）
(module
  (memory (export "memory") 1)

  (global $out (mut i32) (i32.const 0))
  (global $par (mut i32) (i32.const 0))
  (global $sch (mut i32) (i32.const 0))

  (func (export "nc_declare") (result i32)
    ;; region 0：OUT（1,800 B）
    (i32.store8 (i32.const 32) (i32.const 1))       ;; dir = OUT
    (i32.store8 (i32.const 33) (i32.const 0))       ;; align = 0 → 16
    (i32.store16 (i32.const 34) (i32.const 1))      ;; name_id = 1
    (i32.store (i32.const 36) (i32.const 1800))
    ;; region 1：IN params（16 B、name_id = 0xFFFF）
    (i32.store8 (i32.const 48) (i32.const 0))       ;; dir = IN
    (i32.store8 (i32.const 49) (i32.const 0))
    (i32.store16 (i32.const 50) (i32.const 0xFFFF))
    (i32.store (i32.const 52) (i32.const 16))
    ;; region 2：OUT extras schema（17 B、name_id = 0xFFFE）
    (i32.store8 (i32.const 64) (i32.const 1))       ;; dir = OUT
    (i32.store8 (i32.const 65) (i32.const 0))
    (i32.store16 (i32.const 66) (i32.const 0xFFFE))
    (i32.store (i32.const 68) (i32.const 17))
    (i32.const 3))

  (func (export "nc_bind") (result i32)
    (global.set $out (i32.load (i32.const 40)))     ;; region 0 offset
    (global.set $par (i32.load (i32.const 56)))     ;; region 1 offset
    (global.set $sch (i32.load (i32.const 72)))     ;; region 2 offset
    (i32.const 0))

  ;; 自述（精簡 v1）：count=1、version=1；
  ;; entry[0] @+4 = { name_off 13、min 0、max 4095、def 0、type u16 }；名 "hue\0" @+13。
  (func (export "nc_init") (result i32)
    (i32.store (global.get $sch) (i32.const 0x00010001))                       ;; count=1, ver=1
    (i32.store16 (i32.add (global.get $sch) (i32.const 4)) (i32.const 13))    ;; name_off
    (i32.store16 (i32.add (global.get $sch) (i32.const 6)) (i32.const 0))     ;; min
    (i32.store16 (i32.add (global.get $sch) (i32.const 8)) (i32.const 4095))  ;; max
    (i32.store16 (i32.add (global.get $sch) (i32.const 10)) (i32.const 0))    ;; def
    (i32.store8 (i32.add (global.get $sch) (i32.const 12)) (i32.const 0))     ;; type = u16
    (i32.store (i32.add (global.get $sch) (i32.const 13))
               (i32.const 0x00657568))                                         ;; "hue\0"
    (i32.const 0))

  ;; 每 tick：hue = seq × speed（8-bit）+ 每 px 0.4267 hue + extra hue；reverse 反轉空間次序。
  (func (export "nc_tick") (param $seq i32) (param $t i32) (result i32)
    (local $i i32) (local $o i32) (local $hf i32) (local $hue i32) (local $x i32)
    (local $ph i32) (local $spd i32) (local $rev i32) (local $idx i32)
    (local $hx i32)
    (local.set $spd (i32.load16_u (i32.add (global.get $par) (i32.const 4))))
    (if (i32.eqz (local.get $spd)) (then (local.set $spd (i32.const 1))))
    (local.set $rev (i32.load16_u (i32.add (global.get $par) (i32.const 6))))
    ;; extra slot 6 = params block + 2(hdr) + 2*6
    (local.set $hx (i32.load16_u (i32.add (global.get $par) (i32.const 14))))
    (local.set $ph (i32.and (i32.mul (local.get $seq) (local.get $spd))
                            (i32.const 255)))
    (local.set $i (i32.const 0))
    (block $done
      (loop $loop
        (br_if $done (i32.ge_u (local.get $i) (i32.const 600)))
        (local.set $idx (local.get $i))
        (if (local.get $rev)
          (then (local.set $idx (i32.sub (i32.const 599) (local.get $i)))))
        ;; hf = idx × 27962 + (ph << 16) + (hue << 12)（16.16 定點；
        ;;   27962 ≈ 65536×256/600；hue 4095 ≈ 一整圈）
        (local.set $hf (i32.add
          (i32.add
            (i32.mul (local.get $idx) (i32.const 27962))
            (i32.shl (local.get $ph) (i32.const 16)))
          (i32.shl (local.get $hx) (i32.const 12))))
        (local.set $hue (i32.and (i32.shr_u (local.get $hf) (i32.const 16))
                                 (i32.const 255)))
        (local.set $o (i32.add (global.get $out)
                               (i32.mul (local.get $i) (i32.const 3))))
        (local.set $x (local.get $hue))
        (i32.store8 (local.get $o)
          (if (result i32) (i32.lt_u (local.get $x) (i32.const 128))
            (then (i32.mul (local.get $x) (i32.const 2)))
            (else (i32.mul (i32.sub (i32.const 255) (local.get $x)) (i32.const 2)))))
        (local.set $x (i32.and (i32.add (local.get $hue) (i32.const 85))
                               (i32.const 255)))
        (i32.store8 (i32.add (local.get $o) (i32.const 1))
          (if (result i32) (i32.lt_u (local.get $x) (i32.const 128))
            (then (i32.mul (local.get $x) (i32.const 2)))
            (else (i32.mul (i32.sub (i32.const 255) (local.get $x)) (i32.const 2)))))
        (local.set $x (i32.and (i32.add (local.get $hue) (i32.const 170))
                               (i32.const 255)))
        (i32.store8 (i32.add (local.get $o) (i32.const 2))
          (if (result i32) (i32.lt_u (local.get $x) (i32.const 128))
            (then (i32.mul (local.get $x) (i32.const 2)))
            (else (i32.mul (i32.sub (i32.const 255) (local.get $x)) (i32.const 2)))))
        (local.set $i (i32.add (local.get $i) (i32.const 1)))
        (br $loop)))
    (i32.const 0)))
