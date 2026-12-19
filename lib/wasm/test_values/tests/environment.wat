(component
  (import "wasi:cli/environment@0.2.0" (instance $env
    (export "get-arguments" (func (result (list string))))))
  (alias export $env "get-arguments" (func $get))
  (start $get (result (value $args)))
  (export "result" (value $args)))
