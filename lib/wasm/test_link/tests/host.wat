(module
  (import "host" "get" (func $get (result i32)))
  (memory 1)
  (data (i32.const 0) "X")
  (export "get" (func $get))
  (func (export "run") (result i32) (call $get)))
