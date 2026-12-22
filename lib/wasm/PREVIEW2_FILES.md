# WASI Preview 2 files and sockets

The command host links the `wasi:filesystem` and `wasi:sockets` 0.2
interfaces. It uses the same private context and resource limits as
[Preview 1](WASI.md). Guests have no ambient access to the machine's
filesystem, DNS, interfaces or network.

## Files

Provision each directory and any initial files before running the guest.

```gyr
var c = wasi.create()
let root = wasi.preopen(&mut c, "/").unwrap()
wasi.seed_dir(&mut c, root, "work").unwrap()
wasi.seed_file(&mut c, root, "work/input", "hello").unwrap()
let code = wasi.run_preview2(&mut c, binary, &wasm.DEFAULT_LIMITS).unwrap()
let result = wasi.output_file(&c, "/", "work/output").unwrap()
```

The example expects a guest that creates `/work/output`. For read-only
input, use `wasi.restrict` after seeding the mount. Grant the directory and
inheritable rights required by the guest. The directory's mutation flag
and underlying rights must both permit a change.

`filesystem/preopens.get-directories` returns the provisioned directories
and their names. `filesystem/types` supports descriptor reads and writes at
explicit offsets, input and output streams, append, metadata and timestamps,
directory iteration, links, renames, creation, truncation and removal.
Streams retain the descriptor until the last resource using it is dropped.
Paths are UTF-8 and relative to the supplied directory handle. Absolute
paths and symlinks or parent components that would leave it are rejected.
Metadata hashes identify an object and its current metadata within a
context. They are unsuitable for verifying file contents.

## Loopback network

Each context has its own virtual TCP and UDP port space. A guest may bind
a wildcard or loopback address, connect to its own listeners, exchange bytes
through WASI streams and exchange datagrams through connected or unconnected
UDP sockets. A zero bind port chooses a local ephemeral port. The name
resolver recognizes `localhost`, `localhost.`, `127.0.0.1`, `::1` and `[::1]`.
Non-loopback destinations are denied. Services outside this context are
unreachable, including listeners on the host's own loopback interface.

Socket operations use the 0.2 start/finish protocol. Local operations
complete synchronously. An empty accept queue reports `would-block`.
Pollable subscriptions complete immediately in this finite network model.
Options such as hop limits, keepalive and buffer sizes are stored per
socket. They do not simulate packet latency or run background timers.
Stream reads use the host's finite-buffer semantics.

A context can create up to 1,024 socket records, with up to 16 pending
connections per listener. TCP connections also consume virtual descriptors
and file storage. Up to 4,096 datagrams can be queued over the context
lifetime. Each send or receive batch contains at most 64 datagrams and each
payload is limited to 65,507 bytes. Consumed packet storage remains charged
against the context budget.

Run `build/gyr test --locked lib/wasm/test_preview_files/tests` to check
file offsets, read-only grants, UDP address restrictions and TCP stream
exchange.

## Host file snapshots

Use `wasm.wasi.mount` for individual files chosen by the host. A snapshot
copies at most the specified number of bytes into an existing preopen.
Freeze a configuration directory after seeding it, before guest startup.

```gyr
let fd = wasi.preopen(&mut p.ctx, "/host").unwrap()
mount.load(&mut p.ctx, fd, "config.json", trusted_input, 65536).unwrap()
wasi.freeze(&mut p.ctx, fd).unwrap()
_ = wasi.preopen(&mut p.ctx, "/data").unwrap()
// Run the plugin and check that the call succeeded.
mount.save(&p.ctx, "/data", "state.bin", trusted_output, 1048576).unwrap()
```

The example uses a `wasi.Instance`. Pass `p.instance.ctx` for a Rift
plugin. Host paths must come from the embedder. Guest paths are resolved
only in the virtual filesystem. Saving atomically replaces the selected
host file and uses mode 0600 on POSIX. Changes stay private until saved.
Handle errors when processing guest input.

`wasi.quota(&mut c, storage, io)` lowers the context's storage and
per-call I/O ceilings. Storage includes the byte arena for files, sockets,
captured output and HTTP, including superseded extents. Read its current
size with `wasi.storage_used(&c)`. Lowering the ceiling below this value
or raising either limit fails. The other fixed resource limits still apply.
