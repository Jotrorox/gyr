;; Translate gc option bytes to 08 after assembly. No explicit array types.
(component
  (core module $m
    (func (export "echo") (param (ref array)) (result (ref array)) local.get 0))
  (core instance $i (instantiate $m))
  (func (export "echo") (param "s" string) (result string)
    (canon lift (core func $i "echo") gc string-encoding=latin1+utf16)))
