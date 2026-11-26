// std.test.pipe.wire: two streams joined to each other in memory, for a
// test that runs both ends of a protocol at once (std.tls's server and
// client, docs/tls.md §9.3; docs/http.md §8): what end 0 writes, end 1
// reads, and the other way. The two directions are rings of WIRE bytes
// in this module's statics, so a Wire is a number and nothing else; the
// test drives both ends with `await join(a, b)` under .block(). A read
// with nothing to read waits on its direction's flag, which a write
// sets; a write that finds its ring full waits on the other direction
// being read.
//
//     let (w0, w1) = wire.wire()
//     await join(server(w0), client(w1))
use std.stream.Error

pub const WIRE: usize = 32768

pub struct Wire {
    end: u8,
}

struct Ring {
    buf: [u8; WIRE],
    head: usize,
    len: usize,
    closed: bool,     // the writing end closed: reads give Ok(0) once it is empty
    sent: usize,      // bytes written into it in all
}

static var RINGS: [Ring; 2] = [Ring { buf: [0; WIRE], head: 0, len: 0, closed: false, sent: 0 }; 2]
// End k waits to read (a stalled pair of ends is a deadlock, read's Timeout).
static var WAITING: [bool; 2] = [false; 2]
// noise(): one byte written in RATE has a bit flipped, by xorshift32 from X.
static var RATE: u32 = 0
static var X: u32 = 1
static DATA0: Atomic<bool> = Atomic.new(false)
static DATA1: Atomic<bool> = Atomic.new(false)
static ROOM0: Atomic<bool> = Atomic.new(false)
static ROOM1: Atomic<bool> = Atomic.new(false)

// The two ends of an empty wire (what an earlier test left is dropped).
pub fn wire() -> (Wire, Wire) {
    for k in 0..2 {
        RINGS[k].head = 0
        RINGS[k].len = 0
        RINGS[k].closed = false
        RINGS[k].sent = 0
        WAITING[k] = false
    }
    RATE = 0
    (Wire { end: 0 }, Wire { end: 1 })
}

// From now on one byte written in `rate` (either way) has one of its bits
// flipped, chosen by xorshift32 from `seed` (0: no noise): what a fuzzer
// does to the traffic between two ends (docs/tls.md §9.4).
pub fn noise(rate: u32, seed: u32) {
    RATE = rate
    X = if seed == 0 { 1 } else { seed }
}

fn next() -> u32 {
    var x = X
    x = x ^ (x << 13)
    x = x ^ (x >> 17)
    x = x ^ (x << 5)
    X = x
    x
}

// Ring k carries end k's writes to end 1 - k.
async fn wait_data(k: usize) {
    if k == 0 {
        await DATA0.wait()
    } else {
        await DATA1.wait()
    }
}

fn has_data(k: usize) {
    if k == 0 {
        DATA0.store(true)
    } else {
        DATA1.store(true)
    }
}

async fn wait_room(k: usize) {
    if k == 0 {
        await ROOM0.wait()
    } else {
        await ROOM1.wait()
    }
}

fn has_room(k: usize) {
    if k == 0 {
        ROOM0.store(true)
    } else {
        ROOM1.store(true)
    }
}

// A read with nothing to read waits; Ok(0) once the other end closed; and
// Err(Timeout) when the other end waits too, for what this end has not
// written: neither can go on (a test that would hang fails instead).
pub async fn read(w: &mut Wire, buf: &mut [u8]) -> Result<usize, Error> {
    let me = w.end as usize
    let k = 1 - me
    while RINGS[k].len == 0 {
        if RINGS[k].closed {
            WAITING[me] = false
            return Ok(0)
        }
        if WAITING[k] && RINGS[me].len == 0 && !RINGS[me].closed {
            WAITING[me] = false
            return Err(Error.Timeout)
        }
        WAITING[me] = true
        await wait_data(k)
    }
    WAITING[me] = false
    var n: usize = 0
    while n < buf.len() && RINGS[k].len > 0 {
        buf[n] = RINGS[k].buf[RINGS[k].head]
        RINGS[k].head = (RINGS[k].head + 1) % WIRE
        RINGS[k].len -= 1
        n += 1
    }
    has_room(k)
    Ok(n)
}

pub async fn write(w: &mut Wire, data: &[u8]) -> Result<(), Error> {
    let k = w.end as usize
    var i: usize = 0
    while i < data.len() {
        if RINGS[1 - k].closed {
            return Err(Error.Reset)
        }
        while RINGS[k].len == WIRE {
            await wait_room(k)
        }
        while i < data.len() && RINGS[k].len < WIRE {
            let at = (RINGS[k].head + RINGS[k].len) % WIRE
            var b = data[i]
            if RATE != 0 {
                let x = next()
                if x % RATE == 0 {
                    b = b ^ (1 << ((x >> 8) & 7) as u8)
                }
            }
            RINGS[k].buf[at] = b
            RINGS[k].len += 1
            i += 1
        }
        has_data(k)
    }
    RINGS[k].sent += data.len()
    Ok(())
}

// Ends this end's direction: the other end reads what is left, then Ok(0).
pub fn close(w: Wire) {
    let k = w.end as usize
    RINGS[k].closed = true
    has_data(k)
}

// Bytes end k has written in all.
pub fn sent(k: usize) -> usize { RINGS[k].sent }
