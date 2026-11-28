// mote: check --host windows-x86_64
// winlib.dll's exports called from a Mote image (docs/windows.md §3.4):
// each call crosses with Win64's convention twice, the image's call of an
// import (§2.1) and the DLL's thunk in front of the export (§2.2). With
// an argument, mote_div divides by it: 0 ends the process with the trap's
// status (129) and line. test/windows/lib.sh runs it beside the DLL.
use fmt.sink
use os.env
use os.stdio

struct Pair c {
    lo: u16,
    hi: u32,
}

struct Big c {
    a: u32,
    b: u32,
    c: u32,
}

struct Huge c {
    w: u64,
    x: u64,
    y: u64,
    z: u64,
}

extern "C" {
    fn mote_crc32(data: &[u8]) -> u32
    fn mote_calls() -> u32
    fn mote_mix(a: u8, b: i16, c: u32, d: u64, e: f64, f: f32, g: i32, h: u64) -> f64
    fn mote_scale(x: f64, n: u32, y: f32) -> f32
    fn mote_split(v: u32) -> Pair
    fn mote_join(p: Pair) -> u32
    fn mote_big(v: u32) -> Big
    fn mote_sum3(p: Big) -> u32
    fn mote_huge(v: u64) -> Huge
    fn mote_huge_sum(h: Huge) -> u64
    fn mote_span(a: u32, b: u32, c: u32, data: &[u8]) -> u32
    fn mote_sum_squares(n: u32) -> u64
    fn mote_div(a: u32, b: u32) -> u32
}

fn main() -> u8 {
    var out = stdio.stdout()
    let s: [u8; 9] = [0x31, 0x32, 0x33, 0x34, 0x35, 0x36, 0x37, 0x38, 0x39]
    let c = mote_crc32(&s)
    let _ = sink.print(&mut out, "crc32 \"123456789\" = {} (0xCBF43926 = 3421780262)\n", c)
    let _ = sink.print(&mut out, "crc32 \"\" = {}, calls = {}\n", mote_crc32(&s[0..0]), mote_calls())
    let m = mote_mix(1, -2, 3, 4, 0.25, 0.5, -7, 6)
    let _ = sink.print(&mut out, "mix = {}\n", m)
    let _ = sink.print(&mut out, "scale(1.5, 4, 0.25) = {}\n", mote_scale(1.5, 4, 0.25))
    let p = mote_split(0x12345678)
    let _ = sink.print(&mut out, "split: lo {}, hi {}, joined {}\n", p.lo, p.hi, mote_join(p))
    let b = mote_big(7)
    let _ = sink.print(&mut out, "big: {} {} {}, summed {}\n", b.a, b.b, b.c, mote_sum3(b))
    let h = mote_huge(10)
    let _ = sink.print(&mut out, "huge: {} {} {} {}, summed {}\n", h.w, h.x, h.y, h.z, mote_huge_sum(h))
    let _ = sink.print(&mut out, "span: {}\n", mote_span(1, 2, 3, &s))
    let q = mote_sum_squares(100000)
    let _ = sink.print(&mut out, "sum of squares below 100000: {}\n", q)
    let _ = sink.print(&mut out, "100 / 7 = {}\n", mote_div(100, 7))
    if env.count() > 1 {
        let _ = sink.print(&mut out, "1 / 0 = {}\n", mote_div(1, 0))
    }
    if c == 0xCBF43926 && m == 4277.75 && q == 333328333350000 { 0 } else { 1 }
}
