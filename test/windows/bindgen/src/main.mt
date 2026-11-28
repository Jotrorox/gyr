// mote: check --host windows-x86_64
// A header read with Win64's C ABI by bindgen (use c.wincrt, docs/bindgen.md
// §3.1): long is 32 bits there, so labs is fn(i32) -> i32 and llabs
// fn(i64) -> i64; the functions are the Universal CRT's, the one DLL of
// [c] shared (docs/windows.md §2.1). test/windows/run.sh runs it on the
// Windows machine.
use c.wincrt
use fmt.sink
use os.stdio

fn main() -> u8 {
    var out = stdio.stdout()
    let s: [u8; 8] = [0x77, 0x69, 0x6e, 0x64, 0x6f, 0x77, 0x73, 0]
    let n = wincrt.strlen(&s[0])
    let a: i32 = wincrt.labs(-2147483647)
    let b: i64 = wincrt.llabs(-9000000000)
    let _ = sink.print(&mut out, "strlen = {}, labs = {}, llabs = {}\n", n, a, b)
    let _ = sink.print(&mut out, "hypot(8, 15) = {}, ldexp(3, -1) = {}, fmaxf(2.5, -1) = {}\n", wincrt.hypot(8.0, 15.0),
        wincrt.ldexp(3.0, -1), wincrt.fmaxf(2.5, -1.0))
    let u = wincrt.toupper(0x6d)
    let _ = sink.print(&mut out, "toupper('m') = {}\n", u)
    if n == 7 && a == 2147483647 && b == 9000000000 && u == 0x4d { 0 } else { 1 }
}
