# Worker placement and durable file writes

## Pinning a worker

Call `std.thread.affinity()` inside the worker. It returns a snapshot of the calling thread's allowed CPUs. CPU numbers can have gaps, especially inside a container. Use `thread.allows(&mask, cpu)` for numbers below `thread.CPU_MAX` (1024) instead of assuming the first allowed CPU is zero.

```gyr
use hal.host.Errno
use std.thread

fn run_on(cpu: u32, work: fn()) -> Result<(), Errno> {
    let saved = thread.affinity()?
    thread.pin(cpu)?
    work()
    thread.set_affinity(&saved)
}
```

A successful pin applies to the calling OS thread, including all tasks sharing its executor. The OS can still preempt that thread. The caller decides when to restore the saved mask.

| Host | Behavior |
| --- | --- |
| Linux | Uses the calling thread's scheduler mask. The kernel applies its cpuset restrictions. Masks requiring more than 1024 bits can fail with `EINVAL`. |
| Windows | CPU indices 0 through 63 are relative to the thread's primary processor group. The snapshot covers this group only. Restoring it cannot recreate a multi-group scheduling policy. |
| macOS | Returns `ENOTSUP` (45). Darwin affinity tags cannot guarantee a specific processor. |

## Syncing a file

`std.os.file.sync` flushes file data and metadata. `sync_data` requests a data-only flush on Linux, including metadata required to retrieve the bytes. On Windows and macOS it uses a full flush. Their async counterparts are `sync_async` and `sync_data_async`.

```gyr
use hal.host.Errno
use std.os.file

async fn persist(f: &file.File, record: &[u8], offset: u64) -> Result<(), Errno> {
    await file.write_sync_async(f, record, offset, data_only = true)
}
```

Use a file opened for positional writes. The default `data_only = false` requests a full sync. An empty slice still flushes the file. With an active Linux io_uring executor, the write links to a dependent sync. Elsewhere the call performs the operations synchronously. A short write retries the unwritten suffix. An error or cancellation can leave a written prefix. These calls do not implement transaction recovery or synchronize a parent directory.

## Registered Linux batches

`await file.write_registered_async(&f, &mut bytes, offset, chunk, data_only = true)` registers a file and a writable buffer for one batch. The kernel requires a writable mapping for registration even though this operation only reads the bytes. The buffer must be nonempty and fit in 1 to 64 chunks. Each chunk may span 1 to `0x7FFF_0000` bytes. A smaller final chunk is valid. The default sync includes metadata.

The executor reserves the entire chain before adding entries to its submission ring. Each fixed write links to its successor, with one sync at the end. Each operation has a distinct completion slot. The task waits for all completions before releasing its registrations, and cancellation drains outstanding operations before the buffer can be reused. Several ordinary operations can remain in flight alongside the registered batch.

Only one registration pair can be active per executor. Concurrent registration, kernel restrictions, or locked-memory limits can return OS errors. The API returns `ENOSYS` when running without an io_uring executor. Use `write_sync_async` for the portable path. Registration has a cost per batch, so measure the effect for the intended record sizes and flush frequency.
