(module
  (import "state" "counter" (global $n (mut i32)))
  (func $trapping (export "bad")
    (global.set $n (i32.const 41)) unreachable)
  (start $trapping))
