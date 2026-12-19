(component
  (import "seed" (value $seed u32))
  (core func $done (canon task.return (result u32)))
  (core func $yield (canon thread.yield))
  (core module $m
    (import "c" "done" (func $done (param i32)))
    (import "c" "yield" (func $yield (result i32)))
    (func (export "start") (param i32)
      (drop (call $yield))
      (call $done (i32.add (local.get 0) (i32.const 2)))))
  (core instance $i (instantiate $m (with "c" (instance
    (export "done" (func $done)) (export "yield" (func $yield))))))
  (func $start async (param "x" u32) (result u32) (canon lift (core func $i "start") async))
  (start $start (value $seed) (result (value $v)))
  (export "answer" (value $v)))
