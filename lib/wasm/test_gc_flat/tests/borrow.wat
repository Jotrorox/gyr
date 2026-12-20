;; Translate gc option bytes to 08 after assembly.
(component
  (type $item (resource (rep i64)))
  (core func $new (canon resource.new $item))
  (core func $drop (canon resource.drop $item))
  (core module $provider
    (import "r" "new" (func $new (param i64) (result i32)))
    (import "r" "drop" (func $drop (param i32)))
    (func (export "make") (result i32) i64.const 4294967338 call $new)
    (func (export "read") (param i64) (result i64) local.get 0)
    (func (export "close") (param i32) local.get 0 call $drop))
  (core instance $p (instantiate $provider (with "r" (instance
    (export "new" (func $new)) (export "drop" (func $drop))))))
  (func $make (result (own $item)) (canon lift (core func $p "make")))
  (func $read (param "v" (borrow $item)) (result u64) (canon lift (core func $p "read") gc))
  (func $close (param "v" (own $item)) (canon lift (core func $p "close")))
  (core func $open (canon lower (func $make) gc))
  (core func $get (canon lower (func $read) gc))
  (core func $consume (canon lower (func $close) gc))
  (core module $client
    (import "r" "open" (func $open (result (ref extern))))
    (import "r" "get" (func $get (param (ref extern)) (result i64)))
    (import "r" "consume" (func $consume (param (ref extern))))
    (func (export "run") (result i64)
      (local $h (ref extern))
      call $open local.tee $h call $get local.get $h call $consume))
  (core instance $c (instantiate $client (with "r" (instance
    (export "open" (func $open)) (export "get" (func $get)) (export "consume" (func $consume))))))
  (func (export "run") (result u64) (canon lift (core func $c "run") gc)))
