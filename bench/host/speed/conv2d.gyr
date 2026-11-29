// conv2d: a 3×3 convolution in std.simd over an N×N image of f32, REPS
// times: out[y][x] = Σ k[dy][dx]·in[y+dy][x+dx] for the (N−2)×(N−2)
// pixels whose window is inside, eight a step along a row (a simd<f32, 8>:
// two NEON q registers, one AVX2 ymm), the nine products added in the
// kernel's row order, a row's last pixels one at a time in the same order.
// The kernel's nine lanes are splatted once, before the rows. The image,
// from xorshift32, is made before the clock starts; only the passes are
// timed. Prints a checksum of the output on stdout, the passes'
// nanoseconds on stderr (bench/host/run.sh, bench/host/results.md).
// c/conv2d.c is the same with NEON or AVX2 intrinsics, the same operations
// in the same order (a multiply, then an add: std.simd has no fused
// multiply-add), so that both outputs are the same bits.
use os.clock
use os.stdio
use std.fmt
use std.simd

type V = simd.Simd(f32, 8)

const N: u32 = 2048 // BENCH_N
const REPS: u32 = 400 // BENCH_REPS

#[dispatch(avx2, sse2, neon)]
fn conv(img: &[f32], w: usize, h: usize, k: &[f32; 9], out: &mut [f32]) {
    let k0 = V.splat(k[0])
    let k1 = V.splat(k[1])
    let k2 = V.splat(k[2])
    let k3 = V.splat(k[3])
    let k4 = V.splat(k[4])
    let k5 = V.splat(k[5])
    let k6 = V.splat(k[6])
    let k7 = V.splat(k[7])
    let k8 = V.splat(k[8])
    let ow = w - 2
    for y in 0..h - 2 {
        let r0 = y * w
        let r1 = r0 + w
        let r2 = r1 + w
        var x: usize = 0
        while x +% 8 <= ow {
            var acc = V.load(img, r0 + x) * k0
            acc = acc + V.load(img, r0 + x + 1) * k1
            acc = acc + V.load(img, r0 + x + 2) * k2
            acc = acc + V.load(img, r1 + x) * k3
            acc = acc + V.load(img, r1 + x + 1) * k4
            acc = acc + V.load(img, r1 + x + 2) * k5
            acc = acc + V.load(img, r2 + x) * k6
            acc = acc + V.load(img, r2 + x + 1) * k7
            acc = acc + V.load(img, r2 + x + 2) * k8
            acc.store(out, r0 + x)
            x +%= 8
        }
        while x < ow {
            var s: f32 = img[r0 + x] * k[0]
            s = s + img[r0 + x + 1] * k[1]
            s = s + img[r0 + x + 2] * k[2]
            s = s + img[r1 + x] * k[3]
            s = s + img[r1 + x + 1] * k[4]
            s = s + img[r1 + x + 2] * k[5]
            s = s + img[r2 + x] * k[6]
            s = s + img[r2 + x + 1] * k[7]
            s = s + img[r2 + x + 2] * k[8]
            out[r0 + x] = s
            x += 1
        }
    }
}

fn main() {
    let w = N as usize
    var img: [f32; >..] = []
    var r: u32 = 2463534242
    for _ in 0..w * w {
        r ^= r << 13
        r ^= r >> 17
        r ^= r << 5
        img.push((r >> 8) as f32 / 16777216.0)
    }
    let k: [f32; 9] = [0.0625, 0.125, 0.0625, 0.125, 0.25, 0.125, 0.0625, 0.125, 0.0625]
    var out: [f32; >..] = []
    for _ in 0..w * w { out.push(0.0) }
    let t0 = clock.monotonic_ns()
    for _ in 0..REPS {
        conv(&img, w, w, &k, &mut out)
        img[0] = out[0]
    }
    let t1 = clock.monotonic_ns()
    var sum: i64 = 0
    for v in out { sum += (v * 65536.0) as i64 }
    var line: [u8; 96] = [0; 96]
    let n = fmt.write(&mut line, "conv2d {}x{} x {}, 3x3: {}\n", N, N, REPS, sum).unwrap()
    stdio.out(&line[0..n])
    let j = fmt.write(&mut line, "ns {}\n", t1 - t0).unwrap()
    stdio.err(&line[0..j])
}
