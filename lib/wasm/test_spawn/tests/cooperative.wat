(component
  (core type $worker (func (param i64)))
  (core module $slots (table (export "t") i64 1 funcref))
  (core instance $s (instantiate $slots))
  (alias core export $s "t" (core table $t))
  (core func $new (canon thread.new-indirect $worker $t))
  (core func $wake (canon thread.resume-later))
  (core func $return (canon task.return (result u32)))
  (core module $jobs
    (import "s" "t" (table i64 1 funcref))
    (import "c" "new" (func $new (param i64 i64) (result i32)))
    (import "c" "wake" (func $wake (param i32)))
    (import "c" "return" (func $return (param i32)))
    (func $worker (param i64)
      (call $return (i32.wrap_i64 (i64.shr_u (local.get 0) (i64.const 32)))))
    (elem (i64.const 0) $worker)
    (func (export "run") (param i32)
      (call $wake (call $new
        (i64.shl (i64.extend_i32_u (local.get 0)) (i64.const 32)) (i64.const 0x2a00000000)))))
  (core instance $j (instantiate $jobs
    (with "s" (instance $s))
    (with "c" (instance
      (export "new" (func $new)) (export "wake" (func $wake))
      (export "return" (func $return))))))
  (func (export "run") async (param "slot" u32) (result u32)
    (canon lift (core func $j "run") async)))
