# Multiple memories and memory64

Each VM accepts up to `wasm.MAX_MEMORIES` (64) memory indices. The page size
is 65,536 bytes. `Limits.pages` caps the sum of all initial allocations and
growth. Individual declarations can impose smaller maxima. Repeated imports
of the same memory share one allocation and count once against the page
budget. Each memory independently selects `i32` or `i64` addresses. A
memory64 declaration can specify up to 2^48 pages. Actual allocation
still fits within the VM's page budget, capped at 1,024 pages (64 MiB).

Scalar, SIMD and atomic instructions take the selected address type.
The interpreter checks the full unsigned sum of base and immediate offset
before access, so overflowing addresses trap even when the low bits name
a valid byte. Active data offsets, `memory.size`, `memory.grow`, and the
destination and length of `memory.fill` also use that memory's type.
`memory.init` takes an address followed by an i32 segment offset and i32
length. Each address in `memory.copy` follows its own memory. The length
is i64 when both memories are memory64 and i32 otherwise.

## Host API

`memory_count(&vm)` returns the number of memory indices. Between calls,
use `memory_index(&vm, "name")` to resolve an exported memory, or use its
numeric index directly. Sizes and offsets in the host API are **bytes**.
`memory_address_type(&vm, i)` returns `wasm.I32` or `wasm.I64`.

```gyr
let i = wasm.memory_index(&vm, "payload").unwrap()
let size = wasm.memory_size_at(&vm, i).unwrap()
assert(size >= 4)
wasm.write_at(&mut vm, i, 0, "data").unwrap()
var copy: [u8; 4] = [0; 4]
wasm.read_at(&vm, i, 0, &mut copy).unwrap()
```

`memory_size`, `read`, `write` and `Callback.memory` use index zero.
The interpreter checks each transfer against the selected memory's bounds,
including both sides of `memory.copy`. A copy between aliases handles overlap.

## Imported memories

Call `provide_memory` for wasm32 or `provide_memory64` for memory64 once
per module and field pair before initialization. Both copy the supplied
bytes and zero the rest of the initial pages. The VM owns the resulting
memory. Imports and live links must agree on address width and sharing.

```gyr
var vm = wasm.create()
wasm.provide_memory(&mut vm, &wasm.MemoryImport {
    module: "host", name: "payload", initial: 1, maximum: Some(4),
    is_shared: false, data: "initial bytes"
}).unwrap()
wasm.init(&mut vm, binary, &wasm.DEFAULT_LIMITS).unwrap()
```

The host's initial page count must meet the guest minimum. If the guest
declares a maximum, the host must provide one no larger than that value.
Shared declarations require a maximum on both sides. The module and field
names are limited to 256 bytes each. A repeated declaration by the host
returns `Error.Signature`. `init_shared` and threaded entry points can also
provision the conventional shared `env.memory` directly from its declaration.

For live imports from another instance, pass a [`wasm.Link`](LINKING.md)
to `instantiate` naming the exported memory. Use `instance_memory` to
resolve its store index. The importing and exporting instances observe
one another's changes, including growth. Repeated links to the same
memory use one page allocation.

## Growth and threads

`memory.grow` returns the previous size in pages, or `-1` in the memory's
address type when growth would exceed the declared maximum or page budget.
The interpreter charges fuel for new bytes and for bytes it moves to keep
each memory contiguous. It charges before changing any guest memory.

In parallel and threaded calls, workers share only memories marked shared.
Each worker gets its own private declarations. The entry worker's private
memory changes and the shared memory changes remain visible after a
threaded call. The largest private allocation used by a worker during the
call counts toward the team's aggregate page budget for shared growth.
Memory operations hold the team memory lock. Atomic wait and notify use
the memory identity and byte offset, so growth and unrelated memories at
the same offset cannot redirect a notification.

Run `build/gyr test --locked lib/wasm/test_memory/tests` for the
wasm32 suite and `build/gyr test --locked lib/wasm/test_memory64/tests`
for mixed memories, table64, growth, bounds and imports.
`build/gyr test --locked lib/wasm/test_cm64/tests` covers canonical ABI
conversion between address widths and Preview 2 host calls.
