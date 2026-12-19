(module
  (rec (type $cycle (func (param (ref null $cycle)) (result i32))))
  (func $apply (export "apply") (type $cycle)
    (if (result i32) (ref.is_null (local.get 0))
      (then (i32.const 5))
      (else (call_ref $cycle (ref.null $cycle) (local.get 0))))))
