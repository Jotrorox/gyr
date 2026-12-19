(component
  (core type $start (shared (func (param i32))))
  (core module $slots
    (table (export "t") shared 2 (ref null (shared func)))
    (memory (export "prefix") 1 2 shared)
    (memory (export "m") 1 1 shared)
    (global (export "g") (shared mut i32) (i32.const 0)))
  (core instance $s (instantiate $slots))
  (core func $direct (canon thread.spawn-ref $start))
  (core func $indexed (canon thread.spawn-indirect $start (core table $s "t")))
  (core func $count (canon thread.available_parallelism))
  (core module $engine
    (type $start (shared (func (param i32))))
    (type $direct (shared (func (param (ref null $start) i32) (result i32))))
    (type $indirect (shared (func (param i32 i32) (result i32))))
    (type $count (shared (func (result i32))))
    (import "s" "m" (memory 1 1 shared))
    (import "s" "prefix" (memory $prefix 1 2 shared))
    (import "s" "t" (table $t shared 2 (ref null (shared func))))
    (import "s" "g" (global $g (shared mut i32)))
    (import "c" "direct" (func $direct (type $direct)))
    (import "c" "indexed" (func $indexed (type $indirect)))
    (import "c" "count" (func $count (type $count)))
    (func $worker (type $start)
      (if (i32.eq (local.get 0) (i32.const -1)) (then unreachable))
      (if (i32.eqz (local.get 0))
        (then (drop (call $direct (ref.func $worker) (i32.const 20))) (return)))
      ;; Move the backing storage for m after the parent has parked.
      ;; A notify at offset zero in prefix must leave that waiter alone.
      (if (i32.eq (local.get 0) (i32.const 20)) (then
        (if (i32.ne (memory.grow $prefix (i32.const 1)) (i32.const 1)) (then unreachable))
        (if (memory.atomic.notify $prefix (i32.const 0) (i32.const 1)) (then unreachable))))
      (drop (global.atomic.rmw.add seqcst $g (local.get 0)))
      (drop (i32.atomic.rmw.add (i32.const 0) (i32.const 1)))
      (drop (memory.atomic.notify (i32.const 0) (i32.const 1))))
    (elem declare func $worker $count)
    (func (export "run") (param $action i32) (result i32)
      (if (i32.eqz (call $count)) (then unreachable))
      (table.set $t (i32.const 0) (ref.func $worker))
      (if (i32.eq (local.get $action) (i32.const 1)) (then (return (call $direct (ref.null $start) (i32.const 1)))))
      (if (i32.eq (local.get $action) (i32.const 2)) (then (return (call $indexed (i32.const 1) (i32.const 1)))))
      (if (i32.eq (local.get $action) (i32.const 3)) (then (return (call $indexed (i32.const 2) (i32.const 1)))))
      (if (i32.eq (local.get $action) (i32.const 5)) (then
        (table.set $t (i32.const 1) (ref.func $count))
        (return (call $indexed (i32.const 1) (i32.const 1)))))
      (if (i32.eq (local.get $action) (i32.const 6)) (then
        (drop (call $direct (ref.func $worker) (i32.const -1))) (return (i32.const 42))))
      (if (i32.eqz (call $direct (ref.func $worker)
        (select (i32.const 0) (i32.const 20) (i32.eq (local.get $action) (i32.const 7)))))
        (then unreachable))
      (if (i32.eqz (call $indexed (i32.const 0) (i32.const 22))) (then unreachable))
      (if (i32.eq (local.get $action) (i32.const 9)) (then
        (drop (memory.atomic.wait64 (i32.const 8) (i64.const 0) (i64.const -1))) unreachable))
      (if (i32.eq (local.get $action) (i32.const 10)) (then (loop $forever (br $forever))))
      (if (i32.eq (local.get $action) (i32.const 8)) (then
        (if (i32.ne (memory.atomic.wait64 (i32.const 8) (i64.const 0) (i64.const 100000)) (i32.const 2)) (then unreachable))))
      (if (i32.or (i32.eqz (local.get $action)) (i32.eq (local.get $action) (i32.const 8)))
        (then
          (loop $spin
            (br_if $spin (i32.ne (i32.atomic.load (i32.const 0)) (i32.const 2)))))
        (else
          (loop $sleep
            (drop (memory.atomic.wait32 (i32.const 0) (i32.atomic.load (i32.const 0)) (i64.const -1)))
            (br_if $sleep (i32.ne (i32.atomic.load (i32.const 0)) (i32.const 2))))))
      (global.atomic.get seqcst $g)))
  (core instance $e (instantiate $engine
    (with "s" (instance $s))
    (with "c" (instance (export "direct" (func $direct))
      (export "indexed" (func $indexed)) (export "count" (func $count))))))
  (func (export "run") (param "action" u32) (result u32) (canon lift (core func $e "run"))))
