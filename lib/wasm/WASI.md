# WASI Preview 1

`use wasm.wasi` adds the 46 wasm32 `wasi_snapshot_preview1` functions to the
pure Gyr interpreter. The same code runs on macOS, Linux and Windows. The
host explicitly supplies arguments, environment entries, input, virtual
directories and streams. A new context has none of these. Its three standard
descriptors read from or write to private byte buffers.

For components and directly linked 0.2 core modules, see [WASI Preview 2](PREVIEW2.md).

## Running a command

```gyr
use wasm
use wasm.wasi

fn run_job(binary: &[u8]) -> Result<u32, wasm.Error> {
    var c = wasi.create()
    wasi.arg(&mut c, "transform").unwrap()
    wasi.envir(&mut c, "LANG=C").unwrap()
    wasi.stdin(&mut c, "stdin\n").unwrap()
    let fd = wasi.preopen(&mut c, "/work").unwrap()
    wasi.seed_file(&mut c, fd, "input.txt", "input\n").unwrap()
    let status = wasi.run(&mut c, binary, &wasm.DEFAULT_LIMITS)?
    let out = wasi.stdout(&c)
    let err = wasi.stderr(&c)
    // Inspect the captured bytes or copy them before dropping the context.
    Ok(status)
}
```

Setup routines return a WASI errno on failure. The example uses fixed input.
Handle errors when taking input from callers. Supply the program name as the
first argument if the guest expects argv[0]. Each environment entry has the
form `KEY=value`. Embedded NUL bytes in either list are rejected.

`run` instantiates the guest and calls `_start() -> ()`. Normal return yields
`Ok(0)`. `proc_exit(n)` ends the guest and returns `Ok(n)`. A nonzero valid
`proc_raise(n)` ends the guest with `Ok(128 + n)` and records `c.signal`.
Neither operation signals the host. Traps, missing exports and runtime limit
errors are returned as `Err(wasm.Error)`. Output remains available on failure.
Use a fresh context for each job.

For a shared-memory command, use
`wasi.run_threaded(&mut c, binary, &limits, max_threads)`. It also binds
`wasi.thread-spawn` and coordinates worker calls to the same context. A guest
importing that function exports `wasi_thread_start(i32, i32) -> ()`.

## Files and descriptors

Each `preopen` creates an independent, empty in-memory directory. The supplied
name is visible via `fd_prestat_get` and `fd_prestat_dir_name`. A preopen
called `"/"` denotes only that directory. Create preopens before other
resources so libc can discover contiguous descriptors starting at 3.

Paths use slash separators on every platform and resolve relative to the
supplied directory descriptor. Absolute guest paths and attempts to leave
that directory through `..` or symlinks fail with `NOTCAPABLE`. Cross-mount
links and renames fail with `XDEV`. File descriptors retain their inode
across renames, replacement and unlink. Breaking a hard link leaves the
other names intact. File growth zero-fills holes. Data and metadata updates
are synchronous in memory, so sync calls complete immediately.

`seed_dir(&mut c, fd, path)` and `seed_file(&mut c, fd, path, data)` create a
directory or file under an existing directory.
`read_file(&mut c, fd, path)` reads through a live directory descriptor.
To retrieve an output by its original mount name even after the guest closes
or renumbers the descriptor, use `wasi.output_file(&c, "/work", "result.txt")`.
The returned slice borrows the context. Persistence is a host decision.

Rights can only decrease. `fd_fdstat_set_rights` restricts both the descriptor
and what it can pass to children. `path_open` checks required directory rights,
requested inheriting rights, flags and output storage before creating or
truncating a file. Hosts can use the same `RIGHT_*` flags to restrict a
preopen after seeding it. For example, a guest that asks for read access
alone can open an existing file by name with the following grant.

```gyr
wasi.restrict(&mut c, fd, wasi.RIGHT_PATH_OPEN, wasi.RIGHT_FD_READ).unwrap()
```

A guest requesting additional rights will receive `NOTCAPABLE`. Choose a
grant that covers the operations and inheriting rights its libc requests.

## Streams, clocks and entropy

* `wasi.stream(&mut c, request)` creates a connected virtual byte stream.
  `wasi.listen(&mut c, request)` creates a listener offering one such stream
  via `sock_accept`. Pass the returned endpoint's `.fd` to the guest. The
  input ends at EOF after the supplied bytes. Read the response with
  `wasi.reply(&c, &endpoint)`. An exhausted listener returns `AGAIN`.
  These endpoints never open host network connections.
* All four clock IDs use one virtual nanosecond timeline starting at 1.
  Each validated call advances it by 1,000 ns. `poll_oneoff` selects ready
  descriptor events and the earliest relative or absolute deadlines. It
  advances the clock directly to the first deadline if needed, so a guest
  sleep consumes no host sleep time. If nothing can become ready, polling
  returns `AGAIN`. `sched_yield` returns immediately.
* `random_get` fills the requested bytes using `os.sys.try_random` and returns
  `IO` on an operating system entropy failure.

## Embedding and bounds

`wasi.imports()` returns the complete import table. Combine it with other
bindings using distinct IDs and route matching callbacks to
`wasi.dispatch(&mut c, cb)`. The callback is valid only for the current host
call. For a caller with its own memory buffer, `wasi.syscall(&mut c, id,
args, memory)` uses the same table and checks the types and arity. Dispatch
returns a WASI errno in an i32 or `Err(wasm.Error.Exit)` on termination.
Use `wasi.exit_code(&c)` in that case.

The context enforces the following limits in addition to the interpreter's
memory, call depth, value stack and fuel settings.

| Resource | Limit |
| --- | --- |
| Open descriptors including standard streams | 128 |
| Inodes and directory entries | 1,024 each over the context lifetime |
| File and stream storage, including prior buffer allocations | 16 MiB |
| Cumulative I/O and path traversal budget | 64 MiB in byte and lookup units |
| Argument and environment buffers, including terminators | 1 MiB each |
| Expanded path, single component, symlinks followed | 4,096 bytes, 255 bytes, 40 links |
| Vectors per I/O operation | 1,024 |
| Subscriptions per poll | 256 |

Guest memory errors return `FAULT`. Vector and subscription arrays are
snapshotted before output is written, including when input and output buffers
overlap. Run the package tests with
`build/gyr test --locked lib/wasm/test_wasi/tests`.
