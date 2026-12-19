(module
  (type $other (func))
  (type $hold (func (param (ref $other))))
  (rec (type $cycle (func (param (ref null $cycle)) (result i32))))
  (import "x" "apply" (func $apply (type $cycle)))
  (func $f (export "echo") (type $cycle) (i32.const 11))
  (func (export "go") (result i32) (call $apply (ref.func $f))))
