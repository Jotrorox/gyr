;; The component's start function is the embedder's own.
(component
  (import "demo:host/store@0.3.0" (instance $store (export "ready" (func))))
  (alias export $store "ready" (func $ready))
  (start $ready)
  (core module $m (func (export "one") (result i32) i32.const 1))
  (core instance $i (instantiate $m))
  (func (export "one") (result u32) (canon lift (core func $i "one"))))
