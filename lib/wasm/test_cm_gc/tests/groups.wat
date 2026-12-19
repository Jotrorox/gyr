(component
  (core module $provider
    (type $text (array i16))
    (func (export "echo") (param (ref $text)) (result (ref $text)) local.get 0))
  (core instance $i (instantiate $provider))
  (func $echo (param "s" string) (result string)
    (canon lift (core func $i "echo") gc string-encoding=utf16))
  ;; The client needs one recursive group. These are separate groups.
  (core type $s (array i8))
  (core type $ty (func (param (ref $s)) (result (ref $s))))
  (core func $go (canon lower (func $echo) gc (core-type $ty)))
  (core module $consumer
    (rec (type $s (array i8)) (type $ty (func (param (ref $s)) (result (ref $s)))))
    (import "f" "go" (func $go (type $ty)))
    (func (export "test") (type $ty) local.get 0 call $go))
  (core instance $c (instantiate $consumer (with "f" (instance (export "go" (func $go))))))
  (func (export "test") (param "s" string) (result string) (canon lift (core func $c "test") gc)))
