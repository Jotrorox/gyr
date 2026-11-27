// fir: a 32-tap FIR filter in std.simd over N samples of f32, REPS
// times: y[i] = h[0]·x[i] + h[1]·x[i+1] + … + h[31]·x[i+31], sixteen
// outputs a step (a simd<f32, 16>: four NEON q registers, two AVX2 ymm),
// the taps' products added in tap order, the last outputs one at a time in
// the same order. The input, from xorshift32, is made before the clock
// starts; only the passes are timed. Prints a checksum of the outputs on
// stdout, the passes' nanoseconds on stderr (bench/host/run.sh,
// bench/host/results.md). c/fir.c is the same with NEON or AVX2
// intrinsics, the same operations in the same order, so that both outputs
// are the same bits (std.simd has no fused multiply-add, so neither side
// fuses).
use os.clock
use os.stdio
use std.fmt
use std.simd

type V = simd.Simd(f32, 16)

const N: u32 = 4194304 // BENCH_N
const REPS: u32 = 48 // BENCH_REPS
const TAPS: usize = 32

#[dispatch(avx2, sse2, neon)]
fn fir(x: &[f32], h: &[f32; 32], y: &mut [f32]) {
    let n = y.len()
    var i: usize = 0
    while i +% 16 <= n {
        var acc = V.load(x, i) * V.splat(h[0])
        for k in 1..TAPS { acc = acc + V.load(x, i + k) * V.splat(h[k]) }
        acc.store(y, i)
        i +%= 16
    }
    while i < n {
        var s: f32 = x[i] * h[0]
        for k in 1..TAPS { s = s + x[i + k] * h[k] }
        y[i] = s
        i += 1
    }
}

fn main() {
    var x: [f32; >..] = []
    var r: u32 = 2463534242
    for _ in 0..N + 31 {
        r ^= r << 13
        r ^= r >> 17
        r ^= r << 5
        x.push((r >> 8) as f32 / 16777216.0 - 0.5)
    }
    var h: [f32; 32] = [0.0; 32]
    for k in 0..TAPS { h[k] = (k + 1) as f32 / 528.0 }
    var y: [f32; >..] = []
    for _ in 0..N { y.push(0.0) }
    let t0 = clock.monotonic_ns()
    for _ in 0..REPS {
        fir(&x, &h, &mut y)
        x[0] = y[0]
    }
    let t1 = clock.monotonic_ns()
    var sum: i64 = 0
    for v in y { sum += (v * 65536.0) as i64 }
    var line: [u8; 96] = [0; 96]
    let k = fmt.write(&mut line, "fir {} samples x {}, {} taps: {}\n", N, REPS, TAPS, sum).unwrap()
    stdio.out(&line[0..k])
    let j = fmt.write(&mut line, "ns {}\n", t1 - t0).unwrap()
    stdio.err(&line[0..j])
}
