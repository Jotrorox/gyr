(component
  ;; Two instantiations of the same captured definition need separate state.
  (core module $counter
    (global $n (mut i32) (i32.const 0))
    (func (export "next") (result i32)
      (global.set $n (i32.add (global.get $n) (i32.const 1)))
      (global.get $n)))
  (component $factory
    (alias outer 1 0 (core module $captured))
    (core instance $counter (instantiate $captured))
    (func $next (result u32) (canon lift (core func $counter "next")))
    (export "next" (func $next)))
  (instance $one (instantiate $factory))
  (instance $two (instantiate $factory))
  (component $check
    (type $counter (instance (export "next" (func (result u32)))))
    (import "one" (instance $one (type $counter)))
    (import "two" (instance $two (type $counter)))
    (alias export $one "next" (func $a))
    (alias export $two "next" (func $b))
    (core func $left (canon lower (func $a)))
    (core func $right (canon lower (func $b)))
    (core module $test
      (import "calls" "a" (func $a (result i32)))
      (import "calls" "b" (func $b (result i32)))
      (func (export "run") (result i32)
        (i32.or (i32.ne (call $a) (i32.const 1))
          (i32.or (i32.ne (call $a) (i32.const 2))
                  (i32.ne (call $b) (i32.const 1))))))
    (core instance $calls
      (export "a" (func $left))
      (export "b" (func $right)))
    (core instance $i (instantiate $test (with "calls" (instance $calls))))
    (func $run (result (result)) (canon lift (core func $i "run")))
    (export "run" (func $run)))
  (instance $command (instantiate $check
    (with "one" (instance $one))
    (with "two" (instance $two))))
  (export "wasi:cli/run@0.2.0" (instance $command)))
