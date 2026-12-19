(module
  (type $shared (shared (func (result i32))))
  (import "env" "n" (global $n (shared mut i32)))
  (import "env" "t" (table $t shared 1 (ref null (shared func))))
  (global $v (shared (ref (shared i31))) (ref.i31_shared (i32.const 2)))
  (func $set (export "set") (type $shared)
    (table.set $t (i32.const 0) (ref.func $set))
    (drop (global.atomic.rmw.add seqcst $n (i31.get_u (global.get $v))))
    (global.atomic.get seqcst $n)))
