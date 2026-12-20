;; Translate gc option bytes to 08 after assembly.
(component
  (core module $m
    (rec
      (type $base (sub (struct (field i8))))
      (type $none (sub final $base (struct (field i8))))
      (type $some (sub final $base (struct (field i8 i16)))))
    (func (export "echo") (param (ref $base)) (result (ref $base)) local.get 0))
  (core instance $i (instantiate $m))
  (type $t (option s16))
  (func (export "echo") (param "o" $t) (result $t) (canon lift (core func $i "echo") gc)))
