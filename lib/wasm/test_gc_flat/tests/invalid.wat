;; Translate gc option bytes to 08 after assembly.
(component
  (core module $m
    (type $flags (array i8))
    (type $mut (array (mut i8)))
    (type $nullable (array (ref null $flags)))
    (func (export "badflags") (result (ref $flags))
      (array.new_fixed $flags 1 (i32.const 4)))
    (func (export "badbool") (result (ref $flags))
      (array.new_fixed $flags 1 (i32.const 2)))
    (func (export "badmut") (result (ref $mut)) (array.new_fixed $mut 0))
    (func (export "badnull") (result (ref $nullable)) (array.new_fixed $nullable 0)))
  (core instance $i (instantiate $m))
  (func (export "badflags") (result (list (flags "a" "b"))) (canon lift (core func $i "badflags") gc))
  (func (export "badbool") (result (list bool)) (canon lift (core func $i "badbool") gc))
  (func (export "badmut") (result string) (canon lift (core func $i "badmut") gc))
  (func (export "badnull") (result (list string)) (canon lift (core func $i "badnull") gc)))
