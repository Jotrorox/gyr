// blur: an image kernel, a 3x3 Gaussian blur over a WxW 8-bit image,
// ping-ponged between two buffers for PASSES passes, then the image
// summed. Ports Goose's blur.goose (the flat-indexing row, the one
// Goose's summary uses) at commit 1838de45: each access is
// src[y * W + x] with x and y loop counters.
//
// The buffers are growing arrays of main, passed down by reference, as
// Goose's are. Goose marks the kernel checkfree (its analysis proves the
// nine loads from the buffers' lengths); Mote has no such attribute, so
// whatever its optimiser cannot prove stays checked.
use os.stdio
use std.fmt

const W: u32 = 8192 // BENCH_N
const PASSES: u32 = 16

fn xs_next(x: u64) -> u64 {
    var v = x
    v ^= v << 13
    v ^= v >> 7
    v ^= v << 17
    v
}

fn xs_mod(x: u64, k: u64) -> i64 { (x % k) as i64 }

fn print_i64(v: i64) {
    var b: [u8; 32] = [0; 32]
    let n = fmt.write(&mut b, "{}\n", v).unwrap()
    stdio.out(&b[0..n])
}

fn blur(src: &[u8; >..], dst: &mut [u8; >..]) {
    for y in 1..W - 1 {
        for x in 1..W - 1 {
            let i = y * W + x
            let s = src[i - W - 1] as u16 + src[i - W] as u16 * 2 + src[i - W + 1] as u16 +
                src[i - 1] as u16 * 2 + src[i] as u16 * 4 + src[i + 1] as u16 * 2 +
                src[i + W - 1] as u16 + src[i + W] as u16 * 2 + src[i + W + 1] as u16
            dst[i] = (s >> 4) as u8
        }
    }
}

fn main() {
    var a: [u8; >..] = []
    var b: [u8; >..] = []
    var r: u64 = 12345
    for i in 0..W * W {
        r = xs_next(r)
        a.push(xs_mod(r, 256) as u8)
        b.push(0)
    }
    for p in 0..PASSES / 2 {
        blur(&a, &mut b)
        blur(&b, &mut a)
    }
    var total: i64 = 0
    for v in a { total += v as i64 }
    print_i64(W as i64)
    print_i64(total)
}
