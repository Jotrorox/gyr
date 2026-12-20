(component
  (core func $count (canon thread.available_parallelism))
  (core module $m
    (type $ty (shared (func (result i32))))
    (type $plain (func (result i32)))
    (import "c" "count" (func $count (type $ty)))
    (func (export "run") (type $plain) (call $count)))
  (core instance $i (instantiate $m (with "c" (instance (export "count" (func $count))))))
  (func (export "run") (result u32) (canon lift (core func $i "run"))))
