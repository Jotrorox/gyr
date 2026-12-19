(component
  (core type $text (array i8))
  (core type $ret (func (param (ref $text))))
  (core func $done (canon task.return (result string) gc (core-type $ret)))
  (core func $yield (canon thread.yield))
  (core module $worker
    (type $text (array i8))
    (import "c" "done" (func $done (param (ref $text))))
    (import "c" "yield" (func $yield (result i32)))
    (func (export "run") (param (ref $text))
      (drop (call $yield))
      (call $done (local.get 0))))
  (core instance $w (instantiate $worker (with "c" (instance
    (export "done" (func $done)) (export "yield" (func $yield))))))
  (func (export "run") async (param "s" string) (result string)
    (canon lift (core func $w "run") gc async)))
