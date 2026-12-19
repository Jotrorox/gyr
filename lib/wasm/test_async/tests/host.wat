(component
  (import "wasi:cli/environment@0.2.0" (instance $env
    (export "get-arguments" (func async (result (list string))))))
  (alias export $env "get-arguments" (func $get))
  (core module $heap
    (memory (export "m") 1)
    (global $next (mut i32) (i32.const 16))
    (func (export "realloc") (param i32 i32 i32 i32) (result i32)
      (global.get $next)
      (global.set $next (i32.add (global.get $next) (i32.const 16)))))
  (core instance $h (instantiate $heap))
  (core func $args (canon lower (func $get) async (memory (core memory $h "m"))
    (realloc (core func $h "realloc"))))
  (core module $m
    (import "h" "m" (memory 1))
    (import "e" "args" (func $args (param i32) (result i32)))
    (func (export "run") (result i32)
      (if (i32.ne (call $args (i32.const 0)) (i32.const 2)) (then unreachable))
      (if (i32.ne (i32.load (i32.const 4)) (i32.const 1)) (then unreachable))
      (i32.load8_u (i32.load (i32.load (i32.const 0))))))
  (core instance $j (instantiate $m (with "h" (instance $h))
    (with "e" (instance (export "args" (func $args))))))
  (func (export "run") (result u32) (canon lift (core func $j "run"))))
