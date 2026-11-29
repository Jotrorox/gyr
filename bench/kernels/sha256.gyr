// sha256: std.crypto.sha256's software kernel (digest_of: update a byte
// at a time into the block buffer, compress on each whole block, finish's
// padding) over a buffer of MB megabytes, REPS times, each pass with one
// byte changed by the digest before it. The buffer is filled from
// xorshift32 before the clock starts; only the passes are timed. Prints
// the last digest on stdout and the passes' nanoseconds on stderr
// (bench/kernels/run.sh, bench/kernels/results.md). c/sha256.c is the
// same in C.
use os.clock
use os.stdio
use std.crypto.sha256
use std.fmt

const MB: u32 = 64 // BENCH_MB
const REPS: u32 = 2 // BENCH_REPS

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
    let t0 = clock.monotonic_ns()
    var d: [u8; 32] = [0; 32]
    for r in 0..REPS {
        buf[r as usize] = buf[r as usize] ^ d[0]
        d = sha256.digest_of(&buf)
    }
    let t1 = clock.monotonic_ns()
    let digits: [u8; 16] = "0123456789abcdef"
    var hx: [u8; 64] = [0; 64]
    for i in 0..32 {
        hx[i * 2] = digits[(d[i] >> 4) as usize]
        hx[i * 2 + 1] = digits[(d[i] & 15) as usize]
    }
    var line: [u8; 128] = [0; 128]
    let k = fmt.write(&mut line, "sha256 {} MB x {}: {}\n", MB, REPS, &hx).unwrap()
    stdio.out(&line[0..k])
    let j = fmt.write(&mut line, "ns {}\n", t1 - t0).unwrap()
    stdio.err(&line[0..j])
}
