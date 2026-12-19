(component
  (import "arg" (value $arg u32))
  (core module $m
    (func (export "inc") (param i32) (result i32) (i32.add (local.get 0) (i32.const 1))))
  (core instance $i (instantiate $m))
  (func $inc (param "x" u32) (result u32) (canon lift (core func $i "inc")))
  (start $inc (value $arg) (result (value $result)))
  (export "result" (value $result))
  (export "next" (func $inc))
)
