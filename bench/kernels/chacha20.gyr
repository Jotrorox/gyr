// chacha20: std.tls's ChaCha20 (RFC 8439 §2.4: chacha20_xor, the block
// function of §2.3 over a state of sixteen words) encrypting a buffer of
// MB megabytes in place, REPS times, each pass with the next block
// counter. The buffer is filled from xorshift32 before the clock starts;
// only the passes are timed. Prints FNV-1a of the buffer on stdout and
// the passes' nanoseconds on stderr (bench/kernels/run.sh,
// bench/kernels/results.md). c/chacha20.c is the same in C.
use os.clock
use os.stdio
use std.fmt
use std.tls

const MB: u32 = 64 // BENCH_MB
const REPS: u32 = 4 // BENCH_REPS

fn hex32(b: &mut [u8; 8], v: u32) {
    let digits: [u8; 16] = "0123456789abcdef"
    for i in 0..8 { b[i] = digits[((v >> ((28 - i * 4) as u32)) & 15) as usize] }
}

fn main() {
    let n = MB * 1048576
    var buf: [u8; >..] = []
    var x: u32 = 2463534242
    for _ in 0..n {
        x ^= x << 13
        x ^= x >> 17
        x ^= x << 5
        buf.push((x >> 24) as u8)
    }
    var key: [u8; 32] = [0; 32]
    for i in 0..32 { key[i] = i as u8 }
    let nonce: [u8; 12] = [0, 0, 0, 0, 0, 0, 0, 0x4a, 0, 0, 0, 0]
    let t0 = clock.monotonic_ns()
    for r in 0..REPS { tls.chacha20_xor(&key, r * 0x100000, &nonce, &mut buf) }
    let t1 = clock.monotonic_ns()
    var h: u32 = 2166136261
    for b in buf { h = (h ^ b as u32) *% 16777619 }
    var hx: [u8; 8] = [0; 8]
    hex32(&mut hx, h)
    var line: [u8; 64] = [0; 64]
    let k = fmt.write(&mut line, "chacha20 {} MB x {}: {}\n", MB, REPS, &hx).unwrap()
    stdio.out(&line[0..k])
    let j = fmt.write(&mut line, "ns {}\n", t1 - t0).unwrap()
    stdio.err(&line[0..j])
}
