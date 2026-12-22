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

## Bounded service workers

The [service example](../examples/service_workers/src/main.gyr) runs two
TCP executors, two authentication workers, two Lua VMs and one SQLite
writer. Run `build/gyr run examples/service_workers` to send 96 events over
loopback. It checks that 95 events reach the database and that one invalid
tag is rejected. Its fixed key and finite client batch are test fixtures.

Use `thread.pool.start<J, R>(count, limit, launch)` with a zero-argument
launcher that calls `thread.spawn(worker)`. Choose a distinct flat job and
reply type pair per pool. Only one dispatcher can claim a pair at once.
A failed launch stops and joins the workers already started. A worker
owns its long-lived resources and loops on `pool.receive<J, R>()`. Reply
exactly once to each job with `pool.reply(&job, result)`, including errors.
Close resources when `receive` returns `None`. A worker that aborts or
exits early breaks this contract. Use VM limits and explicit error values
for untrusted jobs.

The dispatcher assigns each request a `u64` identifier. `pool.submit`
returns false on overload. The limit covers work waiting in the input
queue, running, and waiting for result collection. Set it between 1 and
`thread.QUEUE`. This reserves completion space even if all workers finish
together. `pool.poll` returns immediately and `pool.take` waits for a
reply when work is outstanding. Results can arrive out of order.
`pool.shutdown` drains work, joins the workers and discards uncollected
replies. Collect required replies first.

For connections, `os.socket.handoff.offer(stream, tag)` consumes an idle
accepted TCP stream. It closes the stream and returns false when the
queue is full. Use a distinct flat tag type for each set of executors.
A worker can block on `handoff.receive<T>()` while it has no other work.
With active sessions use `handoff.poll<T>()` and yield between polls.
`None` from poll means no message. After the last connection, send one
`handoff.stop<T>()` per worker. On a stop marker, drain active tasks
before returning. Each accepted stream has one owner responsible for
closing it. In production bound read time, in-flight sessions and request
sizes independently of the queue depth.

## Supervised children

`os.process.Command` holds up to 128 arguments including the executable
and up to 128 environment edits. Each buffer holds 65,536 bytes including
terminators. Host limits still apply, including the Windows command line
limit of 32,767 UTF-16 code units. A command uses about 140 KiB of local
storage. Reuse it or keep it out of per-session task state.

| Command option | Behavior |
| --- | --- |
| `process.new_group(&mut cmd)` | Start a new group led by the child. |
| `process.detached(&mut cmd)` | Start a new POSIX session or detached Windows process group. Stdio redirection stays under caller control. |
| `process.parent_death(&mut cmd, 9)` | On Linux ask the kernel to signal the child when the spawning thread exits. The child checks the parent ID after arming the signal. Zero disables it. |
| `process.cgroup(&mut cmd, procs)` | On Linux join a delegated cgroup through its absolute `cgroup.procs` path before exec. |
| `process.allow_path(&mut cmd, path, access)` | Enable a Linux Landlock allowlist and grant one absolute file or directory. |

The last group or session option wins. Retain the returned child and
call `wait` or `wait_async` to reap it, including detached children.
`kill_group` requires an unreaped group leader. POSIX uses a negative
process-group ID. Windows supports `SIGBREAK` only for groups attached
to the caller's console. A detached process has no such console.

Linux-only requests on other hosts fail with `ENOSYS`. On Linux, setup
errors are reported by `start` through the exec error pipe. Use a durable
supervisor thread for parent-death handling. The signal follows the
spawning thread and applies to its direct child. To stop descendants
including processes in other sessions, Linux 5.14 and later provide
`os.cgroup.kill_all` on a dedicated cgroup v2 leaf.

On Linux, `cgroup.create(absolute_leaf, memory_bytes, tasks)` creates a
new leaf under a delegated parent. Enable the controllers in the parent
first. Zero leaves a limit at its default. Call `cgroup.attach(&mut cmd,
absolute_leaf)` before starting the process. Reap the children and call
`cgroup.remove(absolute_leaf)` when the leaf is empty. The
[cgroup test](../test/os/cgroup.gyr) takes an unused leaf path as its
only argument.

Check `process.landlock_abi()` for availability. An allowlist requires
ABI 3 or later to cover truncation. Grant `Read`, `ReadExecute`,
`ReadWrite` or `All` with `process.Access`. Include the executable,
loader and required libraries explicitly. The command accepts 64 rules
and 8192 path bytes including terminators. Rules use trusted paths and
apply to the resolved files or directory trees. ABI 5 also restricts
device ioctls and ABI 6 scopes signals. The child sets no-new-privileges
before applying the rules. Network access and previously opened file
descriptors remain separate responsibilities of the supervisor.
