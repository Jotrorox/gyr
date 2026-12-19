(component
  (core module $m
    (rec
      (type $base (sub (struct (field i8))))
      (type $none (sub final $base (struct (field i8))))
      (type $some (sub final $base (struct (field i8 i32)))))
    (func (export "echo") (param (ref $base)) (result (ref $base)) local.get 0)
    (func (export "make") (result (ref $base)) (struct.new $some (i32.const 1) (i32.const 42)))
    (func (export "bad") (result (ref $base)) (struct.new $none (i32.const 1))))
  (core instance $i (instantiate $m))
  (type $t (option u32))
  (func (export "echo") (param "o" $t) (result $t) (canon lift (core func $i "echo") gc))
  (func (export "make") (result $t) (canon lift (core func $i "make") gc))
  (func (export "bad") (result $t) (canon lift (core func $i "bad") gc)))
