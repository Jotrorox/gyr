;; Translate gc option bytes to 08 after assembly. Five flattened
;; parameters overflow only on the async lower. task.return flattens
;; the two-field result into direct arguments.
(component
  (type $answer (tuple u32 string))
  (core func $done (canon task.return (result $answer) gc))
  (core module $worker
    (type $text (array i8))
    (import "c" "ret" (func $ret (param i32 (ref $text))))
    (func (export "step") (param i32 i32 i32 i32 (ref $text))
      local.get 0 local.get 1 i32.add local.get 2 i32.add local.get 3 i32.add local.get 4 call $ret))
  (core instance $w (instantiate $worker (with "c" (instance (export "ret" (func $done))))))
  (func $run async (param "a" u8) (param "b" u16) (param "c" u32) (param "d" u32) (param "e" string)
    (result $answer) (canon lift (core func $w "step") gc async))
  (core func $lower (canon lower (func $run) gc async))
  (core module $caller
    (type $text (array i8))
    (type $args (struct (field i8 i16 i32 i32 (ref $text))))
    (type $answer (struct (field i32 (ref $text))))
    (type $cell (struct (field (mut (ref null $answer)))))
    (import "work" "run" (func $go (param (ref $args) (ref $cell)) (result i32)))
    (func (export "test") (param (ref $text)) (result i32)
      (local $cell (ref $cell)) (local $v (ref $answer))
      (local.set $cell (struct.new_default $cell))
      (if (i32.ne (call $go (struct.new $args
        (i32.const 1) (i32.const 2) (i32.const 3) (i32.const 36) (local.get 0))
        (local.get $cell)) (i32.const 2)) (then unreachable))
      (local.set $v (ref.as_non_null (struct.get $cell 0 (local.get $cell))))
      (if (i32.eqz (ref.eq (local.get 0) (struct.get $answer 1 (local.get $v)))) (then unreachable))
      (struct.get $answer 0 (local.get $v))))
  (core instance $client (instantiate $caller (with "work" (instance (export "run" (func $lower))))))
  (func (export "test") (param "s" string) (result u32) (canon lift (core func $client "test") gc)))
