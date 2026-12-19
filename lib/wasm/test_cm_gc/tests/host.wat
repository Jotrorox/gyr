(component
  (import "wasi:cli/environment@0.2.0" (instance $env
    (export "get-arguments" (func (result (list string))))))
  (alias export $env "get-arguments" (func $get))
  (core type $text (array i16))
  (core type $argv (array (ref $text)))
  (core type $ty (func (result (ref $argv))))
  (core func $args (canon lower (func $get) gc (core-type $ty) string-encoding=utf16))
  (core module $consumer
    (type $text (array i16))
    (type $argv (array (ref $text)))
    (import "env" "args" (func $args (result (ref $argv))))
    (func (export "argv") (result (ref $argv)) call $args))
  (core instance $i (instantiate $consumer
    (with "env" (instance (export "args" (func $args))))))
  (func (export "get") (result (list string))
    (canon lift (core func $i "argv") gc string-encoding=utf16)))
