// The SIMD line counter (docs/simd.md §11): the newlines of stdin, read a
// mebibyte at a time, counted 64 bytes per step by a #[dispatch] function
// with a body per feature set: AVX2, SSE4.2 and SSE2 on x86-64 (a
// simd<u8, 64> is two YMM or four XMM registers), dotprod and NEON on
// AArch64 (four q registers). The dotprod body sums the matches with udot;
// the others subtract the 0xff of each match from byte counters and add
// them up every 255 steps, before a counter can wrap.
use std.cpu
use std.os.stdio
use std.simd

type V = simd.Simd(u8, 64)
type Acc = simd.Simd(u32, 16)

const CHUNK: usize = 1 << 20

static var BUF: [u8; CHUNK] = [0; CHUNK]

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

fn main() -> u8 {
    var total: u64 = 0
    loop {
        match stdio.read_in(&mut BUF) {
            Ok(k) => {
                if k == 0 {
                    break
                }
                total += count_newlines(&BUF[0..k])
            }
            Err(_) => return 1,
        }
    }
    var out: [u8; 24] = [0; 24]
    var at: usize = 23
    out[at] = 10
    loop {
        at -= 1
        out[at] = (total % 10) as u8 + 48
        total /= 10
        if total == 0 {
            break
        }
    }
    stdio.out(&out[at..24])
    0
}
