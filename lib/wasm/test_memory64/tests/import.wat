(module
  (import "h" "mem" (memory $m i64 1 281474976710656))
  (import "h" "mem" (memory $alias i64 1))
  (import "h" "tab" (table $t i64 1 funcref))
  (export "tab" (table $t))
  (func (export "run") (result i64 i64 i32)
    i64.const 1 memory.grow $alias drop
    ref.null func i64.const 1 table.grow $t drop
    memory.size $m
    table.size $t
    i64.const 2 i32.load8_u $alias))
