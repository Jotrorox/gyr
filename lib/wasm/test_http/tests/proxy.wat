(module
  (import "wasi:http/types@0.2.8" "[method]incoming-request.method" (func $method (param i32 i32)))
  (import "wasi:http/types@0.2.8" "[method]incoming-request.consume" (func $consume (param i32 i32)))
  (import "wasi:http/types@0.2.8" "[method]incoming-body.stream" (func $stream (param i32 i32)))
  (import "wasi:http/types@0.2.8" "[constructor]fields" (func $new (result i32)))
  (import "wasi:http/types@0.2.8" "[method]fields.append" (func $append (param i32 i32 i32 i32 i32 i32)))
  (import "wasi:http/types@0.2.8" "[constructor]outgoing-response" (func $response (param i32)(result i32)))
  (import "wasi:http/types@0.2.8" "[method]outgoing-response.set-status-code" (func $set-status (param i32 i32)(result i32)))
  (import "wasi:http/types@0.2.8" "[method]outgoing-response.body" (func $body (param i32 i32)))
  (import "wasi:http/types@0.2.8" "[method]outgoing-body.write" (func $write (param i32 i32)))
  (import "wasi:http/types@0.2.8" "[static]outgoing-body.finish" (func $finish (param i32 i32 i32 i32)))
  (import "wasi:http/types@0.2.8" "[static]response-outparam.set" (func $send (param i32 i32 i32 i32 i64 i32 i32 i32 i32)))
  (import "wasi:io/streams@0.2.8" "[method]output-stream.blocking-splice" (func $splice (param i32 i32 i64 i32)))
  (import "wasi:io/streams@0.2.8" "[resource-drop]output-stream" (func $drop (param i32)))
  (memory (export "memory") 1)
  (data (i32.const 0) "X-Testyes")
  (func (export "wasi:http/incoming-handler@0.2.8#handle") (param $req i32) (param $param i32)
    (local $input i32) (local $fields i32) (local $response i32) (local $body i32) (local $out i32)
    local.get $req i32.const 64 call $method
    i32.const 64 i32.load8_u i32.const 2 i32.ne if unreachable end
    local.get $req i32.const 64 call $consume
    i32.const 68 i32.load i32.const 64 call $stream
    i32.const 68 i32.load local.set $input
    call $new local.tee $fields i32.const 0 i32.const 6 i32.const 6 i32.const 3 i32.const 64 call $append
    local.get $fields call $response local.tee $response i32.const 202 call $set-status if unreachable end
    local.get $response i32.const 64 call $body
    i32.const 68 i32.load local.set $body
    local.get $param i32.const 0 local.get $response i32.const 0 i64.const 0 i32.const 0 i32.const 0 i32.const 0 i32.const 0 call $send
    local.get $body i32.const 64 call $write
    i32.const 68 i32.load local.tee $out local.get $input i64.const 32 i32.const 64 call $splice
    i32.const 64 i32.load8_u if unreachable end
    local.get $out call $drop
    call $new local.tee $fields i32.const 0 i32.const 6 i32.const 6 i32.const 3 i32.const 64 call $append
    local.get $body i32.const 1 local.get $fields i32.const 64 call $finish)
  (func (export "cabi_realloc") (param i32 i32 i32 i32)(result i32) i32.const 2048))
