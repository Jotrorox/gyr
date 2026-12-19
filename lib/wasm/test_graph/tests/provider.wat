(component
  (core module $math
    (func (export "twice") (param i32) (result i32)
      (i32.mul (local.get 0) (i32.const 2))))
  (core instance $m (instantiate $math))
  (func $twice (param "x" u32) (result u32) (canon lift (core func $m "twice")))
  (export "twice" (func $twice)))
