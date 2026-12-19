(component
  (component $provider
    (core module $state
      (global $n (mut i32) (i32.const 0))
      (func (export "drop") (param i32) (global.set $n (local.get 0)))
      (func (export "value") (result i32) (global.get $n)))
    (core instance $s (instantiate $state))
    (alias core export $s "drop" (core func $destroy))
    (type $item (resource (rep i32) (dtor (core func $destroy))))
    (export $public "item" (type $item))
    (type $other (resource (rep i32)))
    (export "other" (type $other))
    (core func $new (canon resource.new $item))
    (core module $factory
      (import "state" "new" (func $new (param i32) (result i32)))
      (func (export "make") (result i32) (call $new (i32.const 47))))
    (core instance $f (instantiate $factory
      (with "state" (instance (export "new" (func $new))))))
    (func $make (result (own $public)) (canon lift (core func $f "make")))
    (func $value (result u32) (canon lift (core func $s "value")))
    (export "make" (func $make))
    (export "value" (func $value)))
  (instance $i (instantiate $provider))
  (component $consumer
    (import "objects" (instance $i
      (export "item" (type $public (sub resource)))
      (export "make" (func (result (own $public))))
      (export "value" (func (result u32)))))
    (alias export $i "item" (type $item))
    (alias export $i "make" (func $make))
    (alias export $i "value" (func $value))
    (core func $drop (canon resource.drop $item))
    (core func $new (canon lower (func $make)))
    (core func $get (canon lower (func $value)))
    (core module $check
      (import "store" "new" (func $new (result i32)))
      (import "store" "drop" (func $drop (param i32)))
      (import "store" "get" (func $get (result i32)))
      (func (export "go") (result i32)
        (call $drop (call $new))
        (call $get)))
    (core instance $j (instantiate $check (with "store" (instance
      (export "new" (func $new)) (export "drop" (func $drop)) (export "get" (func $get))))))
    (func $check (result u32) (canon lift (core func $j "go")))
    (export "check" (func $check)))
  (instance $c (instantiate $consumer (with "objects" (instance $i))))
  (alias export $c "check" (func $check))
  (export "check" (func $check)))
