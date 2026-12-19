;; Deliberate mismatch. An empty list still has to use the declared storage type.
(component
  (core module $m
    (type $wrong (array i16))
    (func (export "empty") (result (ref $wrong)) (array.new_fixed $wrong 0)))
  (core instance $i (instantiate $m))
  (func (export "empty") (result (list u8)) (canon lift (core func $i "empty") gc)))
