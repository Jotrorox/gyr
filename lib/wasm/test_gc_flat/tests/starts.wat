;; The second start receives a string made by the first. Its core
;; function observes identity across the two canonical calls.
(component
  (component $source
    (core module $m
      (type $text (array i8))
      (global $saved (mut (ref null $text)) ref.null $text)
      (func (export "make") (result (ref $text))
        i32.const 71 array.new_fixed $text 1 global.set $saved
        global.get $saved ref.as_non_null)
      (func (export "check") (param (ref $text)) (result i32)
        global.get $saved local.get 0 ref.eq i32.eqz if unreachable end
        i32.const 42))
    (core instance $i (instantiate $m))
    (func $make (result string) (canon lift (core func $i "make") gc))
    (func (export "check") (param "s" string) (result u32) (canon lift (core func $i "check") gc))
    (start $make (result (value $v)))
    (export "word" (value $v)))
  (instance $i (instantiate $source))
  (alias export $i "word" (value $word))
  (alias export $i "check" (func $check))
  (start $check (value $word) (result (value $v)))
  (export "answer" (value $v)))
