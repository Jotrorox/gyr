// Mock network devices for tests of std.net and of what sits on it
// (docs/net.md §10): hal.traits.NetDevice implemented in memory.
//
// MockNet<n> is scripted: put() queues a frame for the stack to receive,
// what the stack sends is captured, and take() hands the captured frames
// to the test, oldest first. Under `mote test` no executor runs, so the
// test is the clock and the loop:
//
//     var dev = mock.mock_net<2048>()
//     dev.put(&ARP_REQUEST)
//     net.service(&mut dev, 0, 1).block()     // one frame in, at 0 ms
//     assert(dev.take(&mut frame))            // the reply
//
// Frames are kept back to back in n bytes, each behind its length (two
// bytes); a frame that does not fit is a failed assert. test.loopback is
// the other mock: a device that hands back what it is sent.

use exec.event
use hal.traits.NetDevice

// A queue of frames in a byte buffer: len bytes used, the next frame at pos.
pub struct Queue {
    pub pos: usize,
    pub len: usize,
    pub frames: usize,
}

pub fn q_put(q: &mut Queue, buf: &mut [u8], frame: &[u8]) -> bool {
    if q.frames == 0 {
        q.pos = 0
        q.len = 0
    }
    if frame.len() > 0xFFFF || frame.len() + 2 > buf.len() - q.len {
        return false
    }
    buf[q.len] = (frame.len() >> 8) as u8
    buf[q.len + 1] = frame.len() as u8
    var i: usize = 0
    while i < frame.len() {
        buf[q.len + 2 + i] = frame[i]
        i += 1
    }
    q.len += 2 + frame.len()
    q.frames += 1
    true
}

pub fn q_take(q: &mut Queue, buf: &[u8], out: &mut [u8; ..1514]) -> bool {
    out.clear()
    if q.frames == 0 {
        return false
    }
    let n = ((buf[q.pos] as usize) << 8) | buf[q.pos + 1] as usize
    var i: usize = 0
    while i < n {
        if i < 1514 {
            out.push(buf[q.pos + 2 + i])
        }
        i += 1
    }
    q.pos += 2 + n
    q.frames -= 1
    true
}

// ---- MockNet ----------------------------------------------------------------

// The fields are public so that a mock can be a static, written as a
// literal (a static's initialiser is a constant expression, which a call
// of mock_net is not): `static var DEV: MockNet<4096> = MockNet { rx: [0;
// 4096], rxq: Queue { pos: 0, len: 0, frames: 0 }, tx: [0; 4096], txq:
// Queue { pos: 0, len: 0, frames: 0 }, sent: 0, received: 0 }`. A test
// uses the functions below.
pub struct MockNet<n: usize> {
    pub rx: [u8; n],
    pub rxq: Queue,
    pub tx: [u8; n],
    pub txq: Queue,
    pub sent: usize,       // frames the stack sent, in all
    pub received: usize,   // frames the stack received, in all
}

pub fn mock_net<n: usize>() -> MockNet<n> {
    MockNet {
        rx: [0; n], rxq: Queue { pos: 0, len: 0, frames: 0 },
        tx: [0; n], txq: Queue { pos: 0, len: 0, frames: 0 },
        sent: 0, received: 0,
    }
}

// Queues a frame for the stack to receive.
pub fn put<n: usize>(m: &mut MockNet<n>, frame: &[u8]) {
    assert(q_put(&mut m.rxq, &mut m.rx, frame))
}

// The oldest frame the stack sent and the test has not taken, into out;
// false, and out empty, when there is none.
pub fn take<n: usize>(m: &mut MockNet<n>, out: &mut [u8; ..1514]) -> bool {
    q_take(&mut m.txq, &m.tx, out)
}

// Frames the stack sent that the test has not taken.
pub fn pending<n: usize>(m: &MockNet<n>) -> usize { m.txq.frames }

pub async fn send<n: usize>(m: &mut MockNet<n>, frame: &[u8]) {
    assert(q_put(&mut m.txq, &mut m.tx, frame))
    m.sent += 1
}

// The next scripted frame. With none queued it waits for ever: a test
// asks for as many frames as it put.
pub async fn recv<n: usize>(m: &mut MockNet<n>, buf: &mut [u8; ..1514]) -> usize {
    loop {
        if q_take(&mut m.rxq, &m.rx, buf) {
            m.received += 1
            return buf.len()
        }
        await event.pending()
    }
}
