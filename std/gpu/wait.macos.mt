// std.gpu on macOS: a frame's fence as a future (docs/gpu.md §5.5). One
// wait thread (std.thread's slot, started at the first wait) takes the
// fences to wait on from a queue, waits in the backend's wait_fence
// (vkWaitForFences; Metal's waitUntilCompleted), and writes a
// byte to the pipe whose read end the waiting task awaits in the
// executor's wake source (kqueue): the executor runs other tasks, or
// sleeps, while the GPU works.

use hal.host
use hal.host.Fd
use os.sys
use os.wake
use os.wake.Interest
use thread
use thread.Thread
use gpu.backend

// What crosses to the wait thread: flat, as a queue's values are.
struct FenceWait {
    device: u64,
    fence: u64,    // 0: the thread ends
    fd: i32,       // the pipe's write end
}

pub affine struct Waiter {
    rd: Fd,
    wr: Fd,
    t: Option<Thread>,   // the wait thread, once started
}

#[thread]
fn fence_waiter() {
    loop {
        let j = thread.qget<FenceWait>()
        if j.fence == 0 {
            break
        }
        let _ = backend.wait_fence(j.device, j.fence)
        let w = host.fd_from_raw(j.fd)
        let one: [u8; 1] = [1]
        let _ = sys.write(&w, &one)
        w.leak()
    }
}

fn waiter() -> Waiter {
    var fds: [i32; 2] = [0, 0]
    let _ = sys.pipe(&mut fds)
    let rd = host.fd_from_raw(fds[0])
    let wr = host.fd_from_raw(fds[1])
    let _ = sys.set_nonblocking(&rd)
    Waiter { rd: rd, wr: wr, t: None }
}

async fn wait(w: &mut Waiter, device: u64, fence: u64) {
    if w.t.is_none() {
        match thread.spawn(fence_waiter) {
            Ok(t) => {
                w.t = Some(t)
            }
            Err(_) => {
                // no slot: wait on the spot
                let _ = backend.wait_fence(device, fence)
                return
            }
        }
    }
    thread.qput(FenceWait { device: device, fence: fence, fd: host.fd_raw(&w.wr) })
    var one: [u8; 1] = [0]
    loop {
        let _ = await wake.ready(&w.rd, Interest.Read)
        if let Ok(n) = sys.read(&w.rd, &mut one) {
            if n == 1 {
                break
            }
        }
    }
}

// Waits on the spot (no executor).
fn wait_here(w: &mut Waiter, device: u64, fence: u64) {
    let _ = w
    let _ = backend.wait_fence(device, fence)
}

fn stop(w: Waiter) {
    let Waiter { rd, wr, t } = w
    if let Some(th) = t {
        thread.qput(FenceWait { device: 0, fence: 0, fd: 0 })
        thread.join(th)
    }
    wake.disarm(&rd)
    let _ = sys.close(rd)
    let _ = sys.close(wr)
}
