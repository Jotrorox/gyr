// A loopback network device for tests (docs/net.md §10): it hands back
// every frame it is sent, so one stack talks to itself, a client task and
// a server task of one program through the stack's task, on the
// executor. lossy(k) makes it lose every k-th frame, which exercises
// retransmission. A frame its n bytes have no room for is lost too.
//
//     let _ = spawn net.run(loopback.loopback<4096>())

use exec.event
use hal.traits.NetDevice
use std.test.net as mock

pub struct Loopback<n: usize> {
    buf: [u8; n],
    q: mock.Queue,
    waiters: u32,
    every: u16,          // lose every `every`-th frame; 0: none
    count: u16,
    pub lost: u16,
}

pub fn loopback<n: usize>() -> Loopback<n> {
    Loopback { buf: [0; n], q: mock.Queue { pos: 0, len: 0, frames: 0 }, waiters: 0, every: 0, count: 0, lost: 0 }
}

// A loopback that loses every k-th frame it is sent.
pub fn lossy<n: usize>(k: u16) -> Loopback<n> {
    Loopback { buf: [0; n], q: mock.Queue { pos: 0, len: 0, frames: 0 }, waiters: 0, every: k, count: 0, lost: 0 }
}

pub async fn send<n: usize>(l: &mut Loopback<n>, frame: &[u8]) {
    l.count +%= 1
    if (l.every != 0 && l.count % l.every == 0) || !mock.q_put(&mut l.q, &mut l.buf, frame) {
        l.lost +%= 1
        return
    }
    let w = l.waiters
    l.waiters = 0
    event.wake_set(w)
}

pub async fn recv<n: usize>(l: &mut Loopback<n>, buf: &mut [u8; ..1514]) -> usize {
    loop {
        l.waiters = l.waiters | event.me()
        if mock.q_take(&mut l.q, &l.buf, buf) {
            return buf.len()
        }
        await event.pending()
    }
}
