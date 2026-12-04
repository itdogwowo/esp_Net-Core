;; pulse_effects.wat — 示範效果（`.nce`）：600 px 白色脈衝帶，ABI v2。
;;
;; 第二個 demo：同 rainbow_effects 一樣自描述，但 extras 有兩個 ——
;;   freq（u16、1..16、預設 4）  ：燈帶上有幾多條脈衝
;;   width（u16、1..2048、預設 1024）：每條脈衝的半寬（相位單位）
;; 標準 slot 0..5 照舊（pixel_n／speed／reverse／step／spacing／offset）。
;;
;; region 表（+32，每項 16 B）：+0 dir、+1 align、+2 name_id、+4 bytes、+8 offset
;;   0: OUT  1800 B（600 px × RGB）
;;   1: IN   NC_MOD_PARAMS_REGION_ID = 0xFFFF、18 B（+0 count u8、+1 ver、+2 slots）
;;   2: OUT  NC_MOD_PARAMS_SCHEMA_ID = 0xFFFE、47 B（2 個 extras）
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
    ;; region 1：IN params（32 B、name_id = 0xFFFF）
    (i32.store8 (i32.const 48) (i32.const 0))       ;; dir = IN
    (i32.store8 (i32.const 49) (i32.const 0))
    (i32.store16 (i32.const 50) (i32.const 0xFFFF))
    (i32.store (i32.const 52) (i32.const 18))
    ;; region 2：OUT extras schema（47 B、name_id = 0xFFFE）
    (i32.store8 (i32.const 64) (i32.const 1))       ;; dir = OUT
    (i32.store8 (i32.const 65) (i32.const 0))
    (i32.store16 (i32.const 66) (i32.const 0xFFFE))
    (i32.store (i32.const 68) (i32.const 47))
    (i32.const 3))

  (func (export "nc_bind") (result i32)
    (global.set $out (i32.load (i32.const 40)))     ;; region 0 offset
    (global.set $par (i32.load (i32.const 56)))     ;; region 1 offset
    (global.set $sch (i32.load (i32.const 72)))     ;; region 2 offset
    (i32.const 0))

  ;; 自述：count = 2
  ;;   entry0 = { name_off 36、"freq"、u16、def 4、   min 1、max 16  }
  ;;   entry1 = { name_off 41、"width"、u16、def 1024、min 1、max 2048 }
  (func (export "nc_init") (result i32)
    (i32.store16 (global.get $sch) (i32.const 2))                           ;; count
    (i32.store16 (i32.add (global.get $sch) (i32.const 2)) (i32.const 0))   ;; version
    ;; entry 0 @ +4
    (i32.store (i32.add (global.get $sch) (i32.const 4)) (i32.const 36))    ;; name_off
    (i32.store8 (i32.add (global.get $sch) (i32.const 8)) (i32.const 0))    ;; type = u16
    (i32.store8 (i32.add (global.get $sch) (i32.const 9)) (i32.const 0))    ;; flags
    (i32.store16 (i32.add (global.get $sch) (i32.const 10)) (i32.const 4))  ;; def = 4
    (i32.store (i32.add (global.get $sch) (i32.const 12)) (i32.const 1))    ;; min = 1
    (i32.store (i32.add (global.get $sch) (i32.const 16)) (i32.const 16))   ;; max = 16
    ;; entry 1 @ +20
    (i32.store (i32.add (global.get $sch) (i32.const 20)) (i32.const 41))   ;; name_off
    (i32.store8 (i32.add (global.get $sch) (i32.const 24)) (i32.const 0))   ;; type = u16
    (i32.store8 (i32.add (global.get $sch) (i32.const 25)) (i32.const 0))   ;; flags
    (i32.store16 (i32.add (global.get $sch) (i32.const 26)) (i32.const 1024)) ;; def
    (i32.store (i32.add (global.get $sch) (i32.const 28)) (i32.const 1))    ;; min = 1
    (i32.store (i32.add (global.get $sch) (i32.const 32)) (i32.const 2048)) ;; max = 2048
    ;; 名 "freq" @ +36（'f','r','e','q',0）
    (i32.store (i32.add (global.get $sch) (i32.const 36))
               (i32.const 0x71657266))
    (i32.store8 (i32.add (global.get $sch) (i32.const 40)) (i32.const 0))
    ;; 名 "width" @ +41（'w','i','d','t','h',0）
    (i32.store (i32.add (global.get $sch) (i32.const 41))
               (i32.const 0x74646977))
    (i32.store8 (i32.add (global.get $sch) (i32.const 45)) (i32.const 104))
    (i32.store8 (i32.add (global.get $sch) (i32.const 46)) (i32.const 0))
    (i32.const 0))

  ;; 每 tick：phase = seq×speed + idx×freq×256（12-bit）；亮度 = 三角脈衝。
  (func (export "nc_tick") (param $seq i32) (param $t i32) (result i32)
    (local $i i32) (local $idx i32) (local $o i32) (local $ph i32)
    (local $spd i32) (local $rev i32) (local $freq i32) (local $wid i32)
    (local $d i32) (local $v i32)
    (local.set $spd (i32.load16_u (i32.add (global.get $par) (i32.const 4))))
    (if (i32.eqz (local.get $spd)) (then (local.set $spd (i32.const 1))))
    (local.set $rev (i32.load16_u (i32.add (global.get $par) (i32.const 6))))
    (local.set $freq (i32.load16_u (i32.add (global.get $par) (i32.const 14))))
    (if (i32.eqz (local.get $freq)) (then (local.set $freq (i32.const 1))))
    (local.set $wid (i32.load16_u (i32.add (global.get $par) (i32.const 16))))
    (if (i32.eqz (local.get $wid)) (then (local.set $wid (i32.const 1))))
    (local.set $i (i32.const 0))
    (block $done
      (loop $loop
        (br_if $done (i32.ge_u (local.get $i) (i32.const 600)))
        (local.set $idx (local.get $i))
        (if (local.get $rev)
          (then (local.set $idx (i32.sub (i32.const 599) (local.get $i)))))
        ;; phase = seq×spd + idx×freq×256（& 4095）
        (local.set $ph (i32.and
          (i32.add (i32.mul (local.get $seq) (local.get $spd))
                   (i32.mul (i32.mul (local.get $idx) (local.get $freq))
                            (i32.const 256)))
          (i32.const 4095)))
        ;; d = |phase - 2048|
        (local.set $d
          (if (result i32) (i32.ge_u (local.get $ph) (i32.const 2048))
            (then (i32.sub (local.get $ph) (i32.const 2048)))
            (else (i32.sub (i32.const 2048) (local.get $ph)))))
        ;; 三角脈衝：d < width → bright = (width-d)×4095/width；否則 0
        (local.set $v (i32.const 0))
        (if (i32.lt_u (local.get $d) (local.get $wid))
          (then (local.set $v (i32.div_u
                  (i32.mul (i32.sub (local.get $wid) (local.get $d))
                           (i32.const 4095))
                  (local.get $wid)))))
        ;; 12-bit → 8-bit（>>4），RGB 同值（白光脈衝）
        (local.set $v (i32.shr_u (local.get $v) (i32.const 4)))
        (local.set $o (i32.add (global.get $out)
                               (i32.mul (local.get $i) (i32.const 3))))
        (i32.store8 (local.get $o) (local.get $v))
        (i32.store8 (i32.add (local.get $o) (i32.const 1)) (local.get $v))
        (i32.store8 (i32.add (local.get $o) (i32.const 2)) (local.get $v))
        (local.set $i (i32.add (local.get $i) (i32.const 1)))
        (br $loop)))
    (i32.const 0)))
