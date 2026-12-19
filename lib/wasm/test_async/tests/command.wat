(component
  (type $exit (result))
  (core func $done (canon task.return (result $exit)))
  (core module $m
    (import "c" "done" (func $done (param i32)))
    (func (export "run") (call $done (i32.const 1))))
  (core instance $w (instantiate $m (with "c" (instance (export "done" (func $done))))))
  (func $run async (result $exit) (canon lift (core func $w "run") async))
  (instance $cmd (export "run" (func $run)))
  (export "wasi:cli/run@0.2.0" (instance $cmd)))
