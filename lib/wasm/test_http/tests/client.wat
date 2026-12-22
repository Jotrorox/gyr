;; Component world in HTTP.md. Returns the response status or 0 if denied.
(module
  (import "wasi:http/types@0.2.12" "[constructor]fields" (func $fields (result i32)))
  (import "wasi:http/types@0.2.12" "[constructor]outgoing-request" (func $request (param i32) (result i32)))
  (import "wasi:http/types@0.2.12" "[method]outgoing-request.set-authority" (func $authority (param i32 i32 i32 i32) (result i32)))
  (import "wasi:http/outgoing-handler@0.2.12" "handle" (func $handle (param i32 i32 i32 i32)))
  (import "wasi:http/types@0.2.12" "[method]future-incoming-response.get" (func $get (param i32 i32)))
  (import "wasi:http/types@0.2.12" "[method]incoming-response.status" (func $status (param i32) (result i32)))
  (memory (export "memory") 1)
  (func (export "cabi_realloc") (param i32 i32 i32 i32) (result i32) unreachable)
  (data (i32.const 0) "example.test")
  (func (export "request") (result i32) (local $r i32)
    call $fields call $request local.tee $r
    i32.const 1 i32.const 0 i32.const 12 call $authority if unreachable end
    local.get $r i32.const 0 i32.const 0 i32.const 64 call $handle
    i32.const 64 i32.load8_u if i32.const 0 return end
    i32.const 72 i32.load i32.const 128 call $get
    i32.const 152 i32.load call $status))
