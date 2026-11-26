// crc32: std.math.crc32's software kernel (update: a byte at a time
// through the table of 256 words) over a buffer of MB megabytes, REPS
// times, the register carried from pass to pass. The buffer is filled
// from xorshift32 before the clock starts; only the passes are timed.
// Prints the CRC on stdout and the passes' nanoseconds on stderr
// (bench/kernels/run.sh, bench/kernels/results.md). c/crc32.c is the
// same in C.
use os.clock
use os.stdio
use std.fmt
use std.math.crc32

const MB: u32 = 64 // BENCH_MB
const REPS: u32 = 16 // BENCH_REPS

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
    let t0 = clock.monotonic_ns()
    var c: u32 = 0xFFFFFFFF
    for _ in 0..REPS { c = crc32.update(c, &buf) }
    let t1 = clock.monotonic_ns()
    var h: [u8; 8] = [0; 8]
    hex32(&mut h, c ^ 0xFFFFFFFF)
    var line: [u8; 64] = [0; 64]
    let k = fmt.write(&mut line, "crc32 {} MB x {}: {}\n", MB, REPS, &h).unwrap()
    stdio.out(&line[0..k])
    let j = fmt.write(&mut line, "ns {}\n", t1 - t0).unwrap()
    stdio.err(&line[0..j])
}
