;; Translate gc option bytes to 08 after assembly.
(component
  (core module $m
    (type $tuple (struct (field i8 i8 i8 i8 i8 i8 i8 i8 i8 i8 i8 i8 i8 i8 i8 i8 i8)))
    (type $args (struct (field (ref $tuple))))
    (func (export "echo") (param (ref $args)) (result (ref $tuple)) local.get 0 struct.get $args 0))
  (core instance $i (instantiate $m))
  (type $tuple (tuple u8 u8 u8 u8 u8 u8 u8 u8 u8 u8 u8 u8 u8 u8 u8 u8 u8))
  (func (export "echo") (param "x" $tuple) (result $tuple) (canon lift (core func $i "echo") gc)))
