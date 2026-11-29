// mote: check --host linux-x86_64
// The line counter's kernel against a plain loop (docs/simd.md §11),
// over every length from 0 to 300 at every offset from 0 to 63 of a buffer
// with newlines where (i * 7) % 13 is 0: the status is 0 when the
// #[dispatch] body this CPU picked agrees with it everywhere, else 1.
// test/simd/run.sh runs it natively on an AArch64 host and, with
// MOTE_CONTAINER_AMD64, as an x86-64 image (AVX2 under QEMU; the SSE
// bodies with the same code).
use std.cpu
use std.simd

type V = simd.Simd(u8, 64)
type Acc = simd.Simd(u32, 16)

static var BUF: [u8; 512] = [0; 512]

#[dispatch(avx2, sse42, sse2, dotprod, neon)]
fn count_newlines(s: &[u8]) -> u64 {
    let nl = V.splat(10)
    let n = s.len()
    var total: u64 = 0
    var i: usize = 0
    if cpu.has(dotprod) {
        let ones = V.splat(1)
        var acc = Acc.splat(0)
        while i +% 64 <= n {   // i <= n: neither sum can wrap
            acc = acc.dot_add((V.load(s, i) == nl).bits(), ones)
            i +%= 64
        }
        total = acc.sum() / 255
    } else {
        while i +% 64 <= n {
            var acc = V.splat(0)
            var k: u32 = 0
            while k < 255 && i +% 64 <= n {
                acc = acc -% (V.load(s, i) == nl).bits()
                i +%= 64
                k +%= 1
            }
            total += acc.sum()
        }
    }
    while i < n {
        if s[i] == 10 {
            total += 1
        }
        i += 1
    }
    total
}

// An array of vectors filled with one, [v; N]: each element the vector
// (the AArch64 and x86-64 backends copied from the value as if it were an
// address, until the CPU-lanes engine's buffers of simd<f32, 4> found it,
// docs/gpu.md §11): 0 when every element is right.
fn filled() -> u8 {
    let v = simd<u32, 4>.from([1, 2, 3, 4])
    var few: [simd<u32, 4>; 3] = [v; 3]
    var many: [simd<u32, 4>; 40] = [v; 40]
    few[1] = few[1].with_lane(2, 9)
    many[37] = many[37].with_lane(0, 7)
    let a = few[0].lane(3) == 4 && few[1].lane(2) == 9 && few[1].lane(1) == 2 && few[2].lane(0) == 1
    let b = many[0].lane(1) == 2 && many[39].lane(3) == 4 && many[37].lane(0) == 7 && many[37].lane(1) == 2
    if a && b { 0 } else { 1 }
}

fn plain(s: &[u8]) -> u64 {
    var n: u64 = 0
    for c in s {
        if c == 10 {
            n += 1
        }
    }
    n
}

fn main() -> u8 {
    if filled() != 0 {
        return 1
    }
    for i in 0..512 {
        BUF[i] = if (i * 7) % 13 == 0 { 10 } else { 65 }
    }
    for off in 0..64 {
        for len in 0..301 {
            let s = &BUF[off..off + len]
            if count_newlines(s) != plain(s) {
                return 1
            }
        }
    }
    0
}
