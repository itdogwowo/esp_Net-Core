;; plugin_v2_lab.wat — ABI v2（統一插件契約）的最小示範／測試替身。
;;
;; 同一份 export 兩個 kind 都用：
;;   nc_declare() -> i32   guest 寫 region 表（+32）並回 region 數
;;   nc_bind()    -> i32   讀 host 填好的 offset（表 +8）
;;   nc_init()    -> i32   0 = OK
;;   nc_tick(seq,time_us) -> i32  每 tick 一次；寫 out region
;;
;; region 表項（16 B）：
;;   +0 dir(u8) +1 align(u8) +2 name_id(u16) +4 bytes(u32) +8 offset(u32) +12 flags(u32)
(module
  (memory (export "memory") 1)

  (global $out (mut i32) (i32.const 0))
  (global $n   (mut i32) (i32.const 0))

  ;; ① declare：1 個 OUT region（4 B、name_id=1）
  (func (export "nc_declare") (result i32)
    ;; dir = OUT(1)
    (i32.store8 (i32.const 32) (i32.const 1))
    ;; align = 0（16）
    (i32.store8 (i32.const 33) (i32.const 0))
    ;; name_id = 1
    (i32.store16 (i32.const 34) (i32.const 1))
    ;; bytes = 4
    (i32.store (i32.const 36) (i32.const 4))
    (i32.const 1))

  ;; ② bind：host 已把 offset 寫入表 +8
  (func (export "nc_bind") (result i32)
    (global.set $out (i32.load (i32.const 40)))
    (i32.const 0))

  ;; ③ init
  (func (export "nc_init") (result i32)
    (i32.const 0))

  ;; 每 tick：out[0]=seq&0xFF, out[1]=time&0xFF, out[2]=0xAA, out[3]=count
  (func (export "nc_tick") (param $seq i32) (param $t i32) (result i32)
    (global.set $n (i32.add (global.get $n) (i32.const 1)))
    (i32.store8 (global.get $out)
                (i32.and (local.get $seq) (i32.const 255)))
    (i32.store8 (i32.add (global.get $out) (i32.const 1))
                (i32.and (local.get $t) (i32.const 255)))
    (i32.store8 (i32.add (global.get $out) (i32.const 2)) (i32.const 170))
    (i32.store8 (i32.add (global.get $out) (i32.const 3)) (global.get $n))
    (i32.const 0)))
