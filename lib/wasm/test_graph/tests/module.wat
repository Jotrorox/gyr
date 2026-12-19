(component
  ;; An imported core module, a core module start function and a direct
  ;; namespace import. Both reads observe the same global after start.
  (core module $source
    (global $n (export "value") (mut i32) (i32.const 5))
    (func $inc (global.set $n (i32.add (global.get $n) (i32.const 1))))
    (start $inc)
    (func (export "read") (result i32) (global.get $n)))
  (component $consumer
    (import "source" (core module $source
      (export "value" (global (mut i32)))
      (export "read" (func (result i32)))))
    (core instance $i (instantiate $source))
    (core module $sink
      (import "input" "read" (func $read (result i32)))
      (import "input" "value" (global $val (mut i32)))
      (func (export "sum") (param i32) (result i32)
        (global.set $val (i32.add (local.get 0) (global.get $val)))
        (i32.add (global.get $val) (call $read))))
    (core instance $j (instantiate $sink (with "input" (instance $i))))
    (func $sum (param "x" u32) (result u32) (canon lift (core func $j "sum")))
    (export "sum" (func $sum)))
  (instance $i (instantiate $consumer (with "source" (core module $source))))
  (alias export $i "sum" (func $sum))
  (export "add" (func $sum)))
