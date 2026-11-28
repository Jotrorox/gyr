// thread.blocking on Windows (docs/threads.md §5.2, docs/windows.md
// §4.6): blocking.mt's names, its pipe a pair of connected loopback
// sockets (os.sys's socket_pair), since the IOCP wake source waits on
// sockets and not on pipes: the thread's end writes a byte to the write
// end (the runtime's WriteFile on the slot's notify handle), and the task
// awaits the read end in the wake source.

use hal.host
use hal.host.Fd
use os.sys
use os.wake
use os.wake.Interest
use thread
use thread.Full

// A blocking call on its thread: its slot, and its socket pair.
pub affine struct Blocking {
    slot: u32,
    rd: Fd,
    wr: Fd,
}

#[intrinsic] fn start_value(f: fn() -> i64, slot: usize) -> i64

// Starts f's program on a thread of its own: f blocks there, not the
// executor. finish awaits what it gives.
pub fn start(f: fn() -> i64) -> Result<Blocking, Full> {
    var fds: [i32; 2] = [0, 0]
    match sys.socket_pair(&mut fds) {
        Ok(_) => {}
        Err(e) => return Err(Full { errno: e.code }),
    }
    let rd = host.fd_from_raw(fds[0])
    let wr = host.fd_from_raw(fds[1])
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
// meanwhile) and gives what its fn gave; the slot is free again.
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
