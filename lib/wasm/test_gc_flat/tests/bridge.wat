;; Translate gc option bytes to 08 after assembly.
(component
  (core module $a
    (type $words (array i16))
    (func (export "echo") (param i32 (ref $words)) (result i32 (ref $words))
      local.get 0 i32.const 1 i32.add local.get 1))
  (core instance $a (instantiate $a))
  (type $pair (tuple u32 (list u16)))
  (func $echo (param "v" $pair) (result $pair) (canon lift (core func $a "echo") gc))
  (core func $go (canon lower (func $echo) gc))
  (core module $b
    (type $words (array i16))
    (import "env" "go" (func $go (param i32 (ref $words)) (result i32 (ref $words))))
    (func (export "run") (param i32 (ref $words)) (result i32)
      local.get 0 local.get 1 call $go
      local.get 1 ref.eq i32.eqz if unreachable end))
  (core instance $b (instantiate $b (with "env" (instance (export "go" (func $go))))))
  (func (export "run") (param "v" $pair) (result u32) (canon lift (core func $b "run") gc)))
