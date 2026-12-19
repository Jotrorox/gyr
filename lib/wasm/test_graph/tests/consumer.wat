(component
  (import "math" (instance $m
    (export "twice" (func (param "x" u32) (result u32)))))
  (alias export $m "twice" (func $twice))
  (core func $twice (canon lower (func $twice)))
  (core module $calc
    (import "dependency" "twice" (func $twice (param i32) (result i32)))
    (func (export "quadruple") (param i32) (result i32)
      (call $twice (call $twice (local.get 0)))))
  (core instance $i (instantiate $calc
    (with "dependency" (instance (export "twice" (func $twice))))))
  (func $four (param "input" u32) (result u32) (canon lift (core func $i "quadruple")))
  (instance $ops (export "apply" (func $four)))
  (export "ops" (instance $ops)))
