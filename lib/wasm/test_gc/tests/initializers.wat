(module
  (type $item (struct (field i32)))
  (type $list (array (mut (ref $item))))
  (type $box (struct (field (ref $list))))
  (global $v (export "v") (ref $box)
    (struct.new $box (array.new_fixed $list 2
      (struct.new $item (i32.const 5)) (struct.new $item (i32.const 42)))))
  (table $t (export "t") 1 (ref $list)
    (array.new_fixed $list 0))
  (elem (table $t) (i32.const 0) (ref $list)
    (item (array.new $list (struct.new $item (i32.const 43)) (i32.const 1))))
  (func (export "go") (result i32)
    (struct.get $item 0
      (array.get $list (struct.get $box 0 (global.get $v)) (i32.const 1))))
  (func (export "table") (result i32)
    (struct.get $item 0
      (array.get $list (table.get $t (i32.const 0)) (i32.const 0)))))
