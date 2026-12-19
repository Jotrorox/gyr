;; Dynamic compact strings from the variant/GC ABI draft.
(component
  (core module $m
    (type $latin (array i8))
    (type $utf16 (array i16))
    (func (export "echo") (param (ref array)) (result (ref array)) local.get 0)
    (func (export "length") (param (ref array)) (result i32) local.get 0 array.len))
  (core instance $i (instantiate $m))
  (func (export "echo") (param "s" string) (result string)
    (canon lift (core func $i "echo") gc string-encoding=latin1+utf16))
  (func (export "length") (param "s" string) (result u32)
    (canon lift (core func $i "length") gc string-encoding=latin1+utf16)))
