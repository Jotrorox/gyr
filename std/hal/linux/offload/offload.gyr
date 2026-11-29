// hal.linux.offload: an ioctl that waits for a bus, on a thread of its own
// (docs/hal_linux.md §2.2): thread.blocking (docs/threads.md §5.2) runs it
// while the executor runs its other tasks. Offload is hal.linux's Ioctl for
// a bus whose transactions are awaited; without an executor (a plain fn
// main) it makes the ioctl on the spot.

use exec.event
use hal.host.{Errno, Fd, fd_from_raw, fd_into_raw, fd_raw}
use hal.linux
use os.sys
use os.wake
use os.wake.Interest
use thread
use thread.blocking

pub struct Offload {
    n: u8,
}

pub fn offload() -> Offload { Offload { n: 0 } }

// The ioctls this program ran on threads of their own so far.
static var COUNT: u32 = 0

pub fn count() -> u32 { COUNT }

// hal.linux.Ioctl.
pub async fn call(o: &mut Offload, fd: &Fd, req: u64, arg: usize) -> Result<i32, Errno> {
    await ioctl_async(fd, req, arg)
}

// What an offloaded ioctl crosses to its thread with (flat: numbers only,
// docs/threads.md §6): the descriptor, the request, the argument's
// address, and the write end of the pipe its result goes back through.
pub struct Job {
    fd: i32,
    req: u64,
    arg: usize,
    out: i32,
}

// The thread fn: one job from the queue, its ioctl made, the result (or
// −errno) written into the job's pipe as eight bytes. Jobs and threads are
// one to one, but a thread may take another call's job (the queue is one
// for every program that offloads): each result goes back through its own
// call's pipe, so no call can be given another's.
#[thread] fn ioctl_job() -> i64 {
    let j = thread.qget<Job>()
    let f = fd_from_raw(j.fd)
    let r: i64 = match linux.ioctl(&f, j.req, j.arg) {
        Ok(v) => v as i64,
        Err(e) => 0 - e.code as i64,
    }
    let _ = fd_into_raw(f)
    var b: [u8; 8] = [0; 8]
    var i: usize = 0
    while i < 8 {
        b[i] = (r >> (i * 8) as u64) as u8
        i += 1
    }
    let o = fd_from_raw(j.out)
    let _ = sys.write(&o, &b)
    let _ = fd_into_raw(o)
    0
}

// An offloaded call's pipe: its result comes back through it. Affine, so
// a task cancelled while it waits closes it with close below, which waits
// for the result first: the thread is done with the call's memory (the
// task's) before the task is gone.
pub affine struct Call {
    rd: Fd,
    wr: Fd,
}

// Reads the call's eight bytes (waiting on the spot) and closes its pipe:
// the result, or −EPIPE when it never came.
fn result(c: Call) -> i64 {
    let Call { rd: rd, wr: wr } = c
    let _ = sys.close(wr)
    var b: [u8; 8] = [0; 8]
    var got: usize = 0
    while got < 8 {
        match sys.read(&rd, &mut b[got..8]) {
            Ok(n) => {
                if n == 0 { break }
                got += n
            }
            Err(e) => if e.code != sys.EINTR { break },
        }
    }
    let _ = sys.close(rd)
    if got < 8 {
        return 0 - sys.EPIPE as i64
    }
    var r: i64 = 0
    var i: usize = 8
    while i > 0 {
        i -= 1
        r = r << 8 | b[i] as i64
    }
    r
}

// Call's closer (docs/async.md §7).
pub fn close(c: Call) { let _ = result(c) }

// ioctl(fd, req, arg) for a request that waits for a bus: with an executor
// on a thread of its own (thread.blocking), the task parked meanwhile and
// the executor running its other tasks; without one, on the spot. arg's
// memory is the caller's, which must stay where it is until this returns:
// a local of the awaiting task, kept in its state across the await (as
// os.wake's buffers are, docs/os.md §3.4). The thread is started before
// its job is queued (it waits in qget), so a job is queued only for a
// thread that runs: a start the OS refuses queues nothing.
pub async fn ioctl_async(fd: &Fd, req: u64, arg: usize) -> Result<i32, Errno> {
    if !event.executor() {
        return linux.ioctl(fd, req, arg)
    }
    var fds: [i32; 2] = [0, 0]
    sys.pipe(&mut fds)?
    let c = Call { rd: fd_from_raw(fds[0]), wr: fd_from_raw(fds[1]) }
    let b = match blocking.start(ioctl_job) {
        Ok(b) => b,
        Err(e) => {
            let Call { rd: rd, wr: wr } = c
            let _ = sys.close(rd)
            let _ = sys.close(wr)
            return Err(Errno { code: e.errno })
        }
    }
    COUNT += 1
    thread.qput(Job { fd: fd_raw(fd), req: req, arg: arg, out: fds[1] })
    let _ = await blocking.finish(b)
    // the thread started for this call may have taken another call's job:
    // this one's result comes when its own job is done
    let _ = await wake.ready(&c.rd, Interest.Read)
    let r = result(c)
    if r < 0 { Err(Errno { code: (0 - r) as i32 }) } else { Ok(r as i32) }
}
