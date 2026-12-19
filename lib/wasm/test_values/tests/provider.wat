(component
  (core module $m
    (func (export "make") (result i32) i32.const 41))
  (core instance $i (instantiate $m))
  (func $make (result u32) (canon lift (core func $i "make")))
  (start $make (result (value $arg)))
  (export "arg" (value $arg) (value u32)))
