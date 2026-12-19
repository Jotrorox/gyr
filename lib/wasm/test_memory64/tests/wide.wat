(module
  (table (export "t") i64 1 funcref)
  (memory $wide (export "wide") i64 1 281474976710656)
  (memory $narrow (export "narrow") 1 2)
  (memory $shared (export "shared") i64 1 8 shared)
  (data (i64.const 2) "ab")
  (data $segment "cd")
  (func (export "bulk") (result i32 i32)
    i64.const 4 i32.const 0 i32.const 2 memory.init $wide $segment
    i32.const 0 i64.const 2 i32.const 4 memory.copy $narrow $wide
    i64.const 8 i32.const 0 i32.const 4 memory.copy $wide $narrow
    i64.const 10 i64.const 8 i64.const 4 memory.copy $wide $wide
    i64.const 12 i32.const 127 i64.const 2 memory.fill $wide
    i32.const 0 i32.load $narrow
    i64.const 8 i32.load $wide offset=2)
  (func (export "size") (result i64) memory.size $wide)
  (func (export "grow") (param i64) (result i64) local.get 0 memory.grow $wide)
  (func (export "atomic") (result i64)
    i64.const 8 i64.const 42 i64.atomic.store $shared
    i64.const 8 i64.const 4 i64.atomic.rmw.add $shared drop
    i64.const 8 i64.atomic.load $shared)
  (func (export "worker") (param i32) (result i64)
    i64.const 1 memory.grow $shared
    i64.const 65536 local.get 0 i32.atomic.rmw.add $shared drop)
  (func (export "vector") (result i32)
    i64.const 32 i64.const 2 v128.load $wide v128.store $shared
    i64.const 32 v128.load $shared i32x4.extract_lane 0)
  (func (export "large") (result i32) i64.const 0 i32.load offset=4294967296)
  (func (export "wrap") (result i32) i64.const 1 i32.load offset=18446744073709551615)
  (func (export "simd-wrap") (result v128) i64.const -1 v128.load offset=1)
  (func (export "atomic-wrap") (result i32) i64.const -1 i32.atomic.load $shared offset=1)
  (func (export "bulk-wrap") i64.const 2 i32.const 0 i64.const -1 memory.fill $wide)
  (func (export "get") (param i64) (result i32) local.get 0 i32.load8_u $wide))
