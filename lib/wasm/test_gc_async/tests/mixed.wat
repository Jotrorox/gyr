(component
  ;; The producer's pending UTF-8 write outlives its call. Each reader
  ;; consumes one fresh future and requests UTF-16 in its own storage.
  (component $provider
    (type $f (future string))
    (core func $new (canon future.new $f))
    (core func $write (canon future.write $f gc async))
    ;; The task.return opcode (0x09) is also the old GC option.
    (core func $done (canon task.return))
    (core module $source
      (type $utf8 (array i8))
      (import "env" "new" (func $new (result i64)))
      (import "env" "write" (func $write (param i32 (ref $utf8)) (result i32)))
      (func (export "begin") (result i32) (local $pair i64)
        (local.set $pair (call $new))
        (if (i32.ne (call $write
            (i32.wrap_i64 (i64.shr_u (local.get $pair) (i64.const 32)))
            (array.new_fixed $utf8 5 (i32.const 120) (i32.const 240) (i32.const 159) (i32.const 140) (i32.const 141)))
            (i32.const -1)) (then unreachable))
        (i32.wrap_i64 (local.get $pair))))
    (core instance $i (instantiate $source
      (with "env" (instance (export "new" (func $new)) (export "write" (func $write))))))
    (func (export "begin") (result $f) (canon lift (core func $i "begin"))))
  (instance $source (instantiate $provider))
  (type $f (future string))
  (core module $heap
    (memory (export "m") 1)
    (func (export "alloc") (param i32 i32 i32 i32) (result i32) (i32.const 16)))
  (core instance $h (instantiate $heap))
  (alias core export $h "m" (core memory $m))
  (alias core export $h "alloc" (core func $alloc))
  (core func $begin (canon lower (func $source "begin")))
  (core func $linear (canon future.read $f (memory $m) (realloc $alloc) string-encoding=utf16 async))
  (core func $gc (canon future.read $f gc string-encoding=utf16 async))
  (core module $client
    (type $utf16 (array i16))
    (type $cell (struct (field (mut (ref null $utf16)))))
    (import "env" "memory" (memory 1))
    (import "env" "begin" (func $begin (result i32)))
    (import "env" "linear" (func $linear (param i32 i32) (result i32)))
    (import "env" "gc" (func $gc (param i32 (ref $cell)) (result i32)))
    (func (export "linear")
      (if (call $linear (call $begin) (i32.const 0)) (then unreachable))
      (if (i32.ne (i32.load (i32.const 4)) (i32.const 3)) (then unreachable))
      (if (i32.ne (i32.load16_u (i32.const 16)) (i32.const 120)) (then unreachable))
      (if (i32.ne (i32.load (i32.const 18)) (i32.const 0xdf0dd83c)) (then unreachable)))
    (func (export "gc") (local $buf (ref $cell)) (local $s (ref $utf16))
      (local.set $buf (struct.new_default $cell))
      (if (call $gc (call $begin) (local.get $buf)) (then unreachable))
      (local.set $s (ref.as_non_null (struct.get $cell 0 (local.get $buf))))
      (if (i32.ne (array.len (local.get $s)) (i32.const 3)) (then unreachable))
      (if (i32.ne (array.get_u $utf16 (local.get $s) (i32.const 1)) (i32.const 0xd83c)) (then unreachable))
      (if (i32.ne (array.get_u $utf16 (local.get $s) (i32.const 2)) (i32.const 0xdf0d)) (then unreachable))))
  (core instance $i (instantiate $client (with "env" (instance
    (export "memory" (memory $m)) (export "begin" (func $begin))
    (export "linear" (func $linear)) (export "gc" (func $gc))))))
  (func (export "linear") (canon lift (core func $i "linear")))
  (func (export "gc") (canon lift (core func $i "gc"))))
