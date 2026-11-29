// thread.blocking (docs/threads.md §5.2): a thread fn that blocks (a C
// call, a sleep) runs on a thread of its own, and a task awaits what it
// gives without blocking its executor: the thread's end writes a byte to a
// pipe whose read end the task awaits in the executor's wake source. Each
// call takes a slot of std.thread's, counted against [threads] max. A
// module of its own: it waits through os.wake, which std.thread does not
// need.
//
//     let b = blocking.start(query).unwrap()
//     let rows = await blocking.finish(b)

use hal.host
use hal.host.Fd
use os.sys
use os.wake
use os.wake.Interest
use thread
use thread.Full

// A blocking call on its thread: its slot, and its pipe.
pub affine struct Blocking {
    slot: u32,
    rd: Fd,
    wr: Fd,
}

// f's program started on a thread of its own in the slot at slot: 0, or a
// negative errno. f names a thread fn giving an i64.
#[intrinsic] fn start_value(f: fn() -> i64, slot: usize) -> i64

// Starts f's program on a thread of its own: f blocks there, not the
// executor. finish awaits what it gives.
pub fn start(f: fn() -> i64) -> Result<Blocking, Full> {
    var fds: [i32; 2] = [0, 0]
    match sys.pipe(&mut fds) {
        Ok(_) => {}
        Err(e) => return Err(Full { errno: e.code }),
    }
    let rd = host.fd_from_raw(fds[0])
    let wr = host.fd_from_raw(fds[1])
    let _ = sys.set_nonblocking(&rd)
    let i = match thread.claim_notify((fds[1] + 1) as u32) {
        Ok(i) => i,
        Err(e) => {
            let _ = sys.close(rd)
            let _ = sys.close(wr)
            return Err(e)
        }
    }
    let r = start_value(f, thread.slot_addr(i))
    if r < 0 {
        thread.release(i)
        let _ = sys.close(rd)
        let _ = sys.close(wr)
        return Err(Full { errno: (0 - r) as i32 })
    }
    Ok(Blocking { slot: i as u32, rd: rd, wr: wr })
}

// Awaits the end of b's thread (the executor sleeps in its wake source
// meanwhile) and gives what its fn gave; the slot is free again. A trap in
// it ends the program, as a plain spawn's does.
pub async fn finish(b: Blocking) -> i64 {
    let Blocking { slot: k, rd: rd, wr: wr } = b
    let i = k as usize
    var one: [u8; 1] = [0]
    while thread.running(i) {
        let _ = await wake.ready(&rd, Interest.Read)
        let _ = sys.read(&rd, &mut one)
    }
    let v = thread.collect(i)
    wake.disarm(&rd)
    let _ = sys.close(rd)
    let _ = sys.close(wr)
    v
}
