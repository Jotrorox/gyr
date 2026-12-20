# Component resources

The component host supports guest-defined resources with
an `i32`, `i64` or non-null `(ref any)` representation. An optional
destructor takes exactly that representation and returns no values. The
[example component](test_resources/tests/handles.wat) defines a factory,
two borrowers and a caller. The caller creates a resource, lends it to
another component, inspects it through its factory, then transfers it back
to be destroyed.

* Each instantiation creates a fresh resource type. A handle from one
  factory cannot be used with a second instance of the same factory.
* `resource.new` creates an owning handle from a representation.
  `resource.rep` reads that representation. Only the component defining
  the resource may use these two operations.
* Passing an `own` value invalidates the sender's handle. The receiver
  gets its own index. Moving a borrowed handle or lending and moving the
  same handle in one call traps.
* Passing a `borrow` value keeps the lender alive until the caller receives the result.
  The component implementing the resource receives its raw representation.
  Other components receive a temporary handle and must release it with
  `resource.drop` before returning. A borrower may lend the resource to a
  nested call.
* Dropping an owning handle runs the destructor once if one was supplied.
  The handle is invalidated before the destructor runs. Dropping a borrow
  leaves the underlying resource alive.

Asynchronous borrowers must drop their temporary handles before calling
`task.return` or `task.cancel`. The caller must receive each subtask's
completion before it can move or drop the owner. For example, the
[concurrent borrowing test](test_async_lower/tests/loans.wat) starts two
subtasks with the same resource. Receiving the first result frees one
loan. The owner remains pinned until the second result arrives, even if
the second subtask has already returned.

All resource indices are opaque and local to the current component graph.
A new `call_component` invocation creates a new graph. Use `with_component`
to pass a returned ownership handle into a later call in the same graph. The
runtime permits 65,536 guest handles and transfer records per graph,
including indices that have been dropped. WASI resources use their own
[Preview 2 host table](PREVIEW2.md).

With the [canonical GC draft](GC.md), `resource.new`, `resource.rep`
and `resource.drop` can use non-null `(ref extern)` handles. The runtime
checks the issuing component and resource type on unboxing. Moving or
dropping the handle invalidates its old box. Each owning handle roots its
representation through collection, including between calls in one session.
The destructor receives the representation after the handle is invalidated.
A local borrow with an i64 representation keeps all 64 bits, including
through a linear-memory adapter. Passing a raw `(ref any)` borrow requires GC.

Run `build/gyr test --locked lib/wasm/test_resources/tests lib/wasm/test_gc_resource/tests` to check the
example, invalid handles, duplicate use, unreturned borrows and resource
type identity. To regenerate the fixture from the repository root, run

```sh
wasm-tools parse lib/wasm/test_resources/tests/handles.wat -o build/handles.wasm
wasm-tools validate build/handles.wasm
wasm-tools strip -a build/handles.wasm -o lib/wasm/test_resources/tests/handles.wasm
build/gyr test lib/wasm/test_resources/tests
```
