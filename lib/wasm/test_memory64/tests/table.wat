(module
  (type $sig (func (result i32)))
  (table $narrow (export "narrow") 2 funcref)
  (table $wide (export "wide") i64 4 18446744073709551615 funcref)
  (func $a (type $sig) i32.const 42)
  (func $b (type $sig) i32.const 7)
  (elem (table $wide) (i64.const 0) func $a)
  (elem $segment func $b)
  (func (export "bulk") (result i32 i32)
    i64.const 1 i32.const 0 i32.const 1 table.init $wide $segment
    i32.const 0 i64.const 0 i32.const 2 table.copy $narrow $wide
    i64.const 0 ref.null func i64.const 4 table.fill $wide
    i64.const 2 i32.const 0 i32.const 2 table.copy $wide $narrow
    i64.const 0 i64.const 2 i64.const 2 table.copy $wide $wide
    i64.const 2 i64.const 1 table.get $wide table.set $wide
    i64.const 0 call_indirect $wide (type $sig)
    i64.const 2 call_indirect $wide (type $sig))
  (func (export "tail") (param i64) (result i32)
    local.get 0 return_call_indirect $wide (type $sig))
  (func (export "size") (result i64) table.size $wide)
  (func (export "grow") (param i64) (result i64)
    ref.null func local.get 0 table.grow $wide))
