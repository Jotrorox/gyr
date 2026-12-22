;; Small loops that keep an interpreter busy. Each takes a round count.
;; Regenerate with wasm-tools parse guest.wat | wasm-tools strip -a -o guest.wasm.
(module
  (memory 2)
  ;; Integer arithmetic on locals.
  (func (export "loop") (param $n i32) (result i32)
    (local $i i32) (local $x i32)
    (local.set $x (i32.const 1))
    (loop $next
      (local.set $x (i32.xor
        (i32.mul (local.get $x) (i32.const 31))
        (i32.shr_u (local.get $x) (i32.const 7))))
      (local.set $x (i32.add (local.get $x) (local.get $i)))
      (local.set $i (i32.add (local.get $i) (i32.const 1)))
      (br_if $next (i32.lt_u (local.get $i) (local.get $n))))
    (local.get $x))
  ;; A byte sieve with one round per run of the outer loop.
  (func (export "sieve") (param $n i32) (result i32)
    (local $i i32) (local $j i32) (local $count i32)
    (loop $round
      (memory.fill (i32.const 0) (i32.const 1) (i32.const 8192))
      (local.set $count (i32.const 0))
      (local.set $i (i32.const 2))
      (loop $outer
        (if (i32.load8_u (local.get $i)) (then
          (local.set $count (i32.add (local.get $count) (i32.const 1)))
          (local.set $j (i32.mul (local.get $i) (i32.const 2)))
          (block $done (loop $inner
            (br_if $done (i32.ge_u (local.get $j) (i32.const 8192)))
            (i32.store8 (local.get $j) (i32.const 0))
            (local.set $j (i32.add (local.get $j) (local.get $i)))
            (br $inner)))))
        (local.set $i (i32.add (local.get $i) (i32.const 1)))
        (br_if $outer (i32.lt_u (local.get $i) (i32.const 8192))))
      (local.set $n (i32.sub (local.get $n) (i32.const 1)))
      (br_if $round (local.get $n)))
    (local.get $count))
  ;; Calls and returns.
  (func $fib (export "fib") (param $n i32) (result i32)
    (if (result i32) (i32.lt_s (local.get $n) (i32.const 2))
      (then (local.get $n))
      (else (i32.add
        (call $fib (i32.sub (local.get $n) (i32.const 1)))
        (call $fib (i32.sub (local.get $n) (i32.const 2)))))))
  ;; Floating point: x = x * r * (1 - x).
  (func (export "float") (param $n i32) (result i32)
    (local $x f64)
    (local.set $x (f64.const 0.3))
    (loop $next
      (local.set $x (f64.mul
        (f64.mul (local.get $x) (f64.const 3.9))
        (f64.sub (f64.const 1) (local.get $x))))
      (local.set $n (i32.sub (local.get $n) (i32.const 1)))
      (br_if $next (local.get $n)))
    (i32.trunc_f64_s (f64.mul (local.get $x) (f64.const 1000000)))))
