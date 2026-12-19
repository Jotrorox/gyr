# Multiple wasm32 memories

Each VM accepts up to `wasm.MAX_MEMORIES` (64) memory indices. The page size
is 65,536 bytes. `Limits.pages` caps the sum of all initial allocations and
growth. Individual declarations can impose smaller maxima. Repeated imports
of the same memory share one allocation and count once against the page
budget. The interpreter supports wasm32 offsets and rejects memory64.

## Host API

`memory_count(&vm)` returns the number of memory indices. Between calls,
use `memory_index(&vm, "name")` to resolve an exported memory, or use its
numeric index directly. Sizes and offsets in the host API are **bytes**.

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

Call `provide_memory` once for each permitted module and field pair before
initialization. It copies the supplied bytes. The rest of the initial pages
are zero. The VM owns the resulting memory.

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

`memory.grow` returns the previous size in pages, or the wasm32 value
`-1` when a declared maximum or the aggregate page budget would be exceeded.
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
standalone regression suite.
