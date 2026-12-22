;; Pause inside a small frame, then return to a caller with a larger
;; operand stack on a new lane. Regenerate with wasm-tools parse.
(module
  (func $spin (param i32)
    (loop $again
      (br_if $again (local.tee 0 (i32.sub (local.get 0) (i32.const 1))))))
  (func (export "resume") (param i32) (result i32)
    (call $spin (local.get 0))
    (i32.add (i32.const 1)
      (i32.add (i32.const 2)
        (i32.add (i32.const 3) (i32.const 36))))))
