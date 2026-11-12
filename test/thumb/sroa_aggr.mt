// mote: ir --target rp2350
// Slots to registers (docs/passes.md §9) for the aggregates a DMA start
// passes by value: a struct with a slice (a reference is a scalar), one
// with an enum without payloads (its register holds the tag: get_tag and
// set_tag become copies), and one with a field of no bytes (`z: ()`,
// nothing to move). After pass inline main has no slot left: the slice's
// length and the control word are constants, and only the stores remain
// (test/dma/ws2812.mt: 2124 bytes on the RP2350 before, 1780 after).
enum Dir { ToDevice, FromDevice }

struct Target { addr: u32, dreq: u8, dir: Dir }
struct Buf { s: &mut [u32], size: u8 }
struct Chan { z: () }
struct Job { ch: Chan, buf: Buf, count: u32 }

static var FRAME: [u32; 4] = [1, 2, 3, 4]
static var OUT: [u32; 4] = [0; 4]

fn ctrl(size: u8, t: Target) -> u32 {
    var c: u32 = 1 | (size as u32 & 3) << 2 | (t.dreq as u32 & 63) << 17
    if t.dir == Dir.ToDevice { c |= 16 }
    c
}

fn start(c: Chan, b: Buf, t: Target) -> Job {
    let n = b.s.len() as u32
    OUT[0] = t.addr
    OUT[1] = n
    OUT[2] = ctrl(b.size, t)
    Job { ch: c, buf: b, count: n }
}

fn main() -> never {
    let j = start(Chan { z: () }, Buf { s: &mut FRAME, size: 4 }, Target { addr: 0x50200010, dreq: 0, dir: Dir.ToDevice })
    OUT[3] = j.count + j.buf.size as u32
    loop {}
}
