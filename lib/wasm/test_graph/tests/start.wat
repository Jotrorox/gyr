(component
  ;; A component start, separate from a core module's own start, must run
  ;; before the next component observes the mutable state.
  (core module $init
    (global $n (mut i32) (i32.const 0))
    (func (export "start") (global.set $n (i32.const 9)))
    (func (export "get") (result i32) (global.get $n)))
  (component $provider
    (alias outer 1 0 (core module $init))
    (core instance $i (instantiate $init))
    (func $start (canon lift (core func $i "start")))
    (start $start)
    (func $read (result u32) (canon lift (core func $i "get")))
    (export "get" (func $read)))
  (component $wrapper
    (import "factory" (component $factory
      (export "get" (func (result u32)))))
    (instance $state (instantiate $factory))
    (alias export $state "get" (func $get))
    (export "read" (func $get)))
  (instance $i (instantiate $wrapper (with "factory" (component $provider))))
  (export "state" (instance $i)))
