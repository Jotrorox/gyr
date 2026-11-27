// mote: prof --host linux-aarch64 --samples lines.samples
// The known-hot program of docs/prof.md §7: bench/simd/count_lines.mt's
// count_newlines (docs/simd.md §11), over a mebibyte of text in memory
// counted ROUNDS times (argv[1] in decimal, else 100000), so that no system
// call's time is in the profile and more than 95 % of the samples are the
// kernel's. test/prof/run.sh profiles it on each source that runs here;
// test/prof/overhead.sh times it plain and profiled.
use std.cpu
use std.os.env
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

// Lines of 75 bytes, as bench/simd/run.sh's file.
fn fill() {
    let line = "the quick brown fox jumps over the lazy dog, and then it naps for a while\n"
    var i: usize = 0
    while i < CHUNK {
        BUF[i] = line[i % line.len()]
        i += 1
    }
}

fn rounds() -> u64 {
    var buf: [u8; 16] = [0; 16]
    match env.arg(1, &mut buf) {
        Some(n) => {
            var v: u64 = 0
            var i: usize = 0
            while i < n && i < 16 {
                v = v * 10 + (buf[i] - 48) as u64
                i += 1
            }
            v
        }
        None => 100000,
    }
}

fn main() -> u8 {
    fill()
    let r = rounds()
    var total: u64 = 0
    var k: u64 = 0
    while k < r {
        total += count_newlines(&BUF)
        k += 1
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
