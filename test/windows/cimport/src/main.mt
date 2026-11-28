// mote: check --host windows-x86_64
// C functions of Windows's DLLs beyond the runtime's kernel32 calls
// (docs/windows.md §2.1, §2.2), each block naming its DLL with #[link]:
// the Universal CRT's strlen, ldexp (a double in xmm0 and an int in the
// second slot, rdx), hypot, qsort with a #[c_callback] comparison and
// qsort_s, whose fifth argument is on the stack and whose callback takes
// three; user32's CharUpperBuffA; ws2_32's htonl; kernel32's FoldStringA,
// whose second slice straddles r9 and the stack, and CopyFileExW, whose
// progress routine Windows calls with nine arguments, the last five on
// the stack. test/windows/run.sh runs it on the Windows machine.
use fmt.sink
use os.file
use os.stdio

#[link("ucrt")]
extern "C" {
    fn strlen(s: &u8) -> usize
    fn ldexp(x: f64, e: i32) -> f64
    fn hypot(x: f64, y: f64) -> f64
    fn qsort(base: &mut u32, n: usize, size: usize, cmp: fn(&u32, &u32) -> i32)
    fn qsort_s(base: &mut u32, n: usize, size: usize, cmp: fn(&mut [u32; 1], &u32, &u32) -> i32, ctx: &mut [u32; 1])
}

#[link("user32")]
extern "C" {
    fn CharUpperBuffA(s: &mut u8, n: u32) -> u32
}

#[link("ws2_32")]
extern "C" fn htonl(v: u32) -> u32

#[link("kernel32")]
extern "C" {
    fn FoldStringA(flags: u32, src: &[u8], dst: &mut [u8]) -> i32
    fn CopyFileExW(src: &u16, dst: &u16, progress: fn(i64, i64, i64, i64, u32, u32, *u8, *u8, &mut [u32; 1]) -> u32,
        data: &mut [u32; 1], cancel: ?&i32, flags: u32) -> i32
}

#[c_callback]
fn up(a: &u32, b: &u32) -> i32 {
    let x: u32 = a
    let y: u32 = b
    if x < y { -1 } else if x > y { 1 } else { 0 }
}

#[c_callback]
fn down(calls: &mut [u32; 1], a: &u32, b: &u32) -> i32 {
    calls[0] += 1
    let x: u32 = a
    let y: u32 = b
    if x > y { -1 } else if x < y { 1 } else { 0 }
}

static var TOTAL: i64 = 0

#[c_callback]
fn progress(total: i64, done: i64, stream_size: i64, stream_done: i64, stream: u32, reason: u32, src: *u8, dst: *u8,
    calls: &mut [u32; 1]) -> u32 {
    calls[0] += 1
    if stream == 1 && stream_size == total && done <= total && stream_done == done && !src.is_null() && !dst.is_null() {
        TOTAL = total
    }
    if reason > 1 { 1 } else { 0 }   // PROGRESS_CONTINUE
}

fn wide(s: &[u8], out: &mut [u16; 32]) {
    var i: usize = 0
    for b in s {
        out[i] = b as u16
        i += 1
    }
    out[i] = 0
}

fn main() -> u8 {
    var out = stdio.stdout()
    let text: [u8; 6] = [0x6d, 0x6f, 0x74, 0x65, 0x21, 0]
    let n = strlen(&text[0])
    let _ = sink.print(&mut out, "strlen(\"mote!\") = {}\n", n)
    let _ = sink.print(&mut out, "ldexp(1.5, 4) = {}, hypot(5, 12) = {}\n", ldexp(1.5, 4), hypot(5.0, 12.0))
    var a: [u32; 8] = [42, 7, 19, 3, 88, 1, 56, 23]
    qsort(&mut a[0], 8, 4, up)
    let _ = sink.print(&mut out, "qsort up: {} {} {} {} {} {} {} {}\n", a[0], a[1], a[2], a[3], a[4], a[5], a[6], a[7])
    var calls: [u32; 1] = [0]
    qsort_s(&mut a[0], 8, 4, down, &mut calls)
    let _ = sink.print(&mut out, "qsort_s down: {} {} {} {} {} {} {} {}, the callback called: {}\n", a[0], a[1], a[2],
        a[3], a[4], a[5], a[6], a[7], if calls[0] > 0 { "yes" } else { "no" })
    var word: [u8; 5] = [0x77, 0x69, 0x6e, 0x36, 0x34]
    let k = CharUpperBuffA(&mut word[0], 5)
    let _ = sink.print(&mut out, "CharUpperBuffA: {} ", k)
    stdio.out(&word)
    stdio.out("\n")
    let _ = sink.print(&mut out, "htonl(0x01020304) = {} (0x04030201)\n", htonl(0x01020304))
    let src: [u8; 3] = [0x61, 0x62, 0x63]
    var dst: [u8; 16] = [0; 16]
    let f = FoldStringA(0x10, &src, &mut dst)
    let _ = sink.print(&mut out, "FoldStringA: {} ", f)
    stdio.out(&dst[0..3])
    stdio.out("\n")
    // a file to copy, and CopyFileExW's progress routine
    let body: [u8; 100] = [0x2a; 100]
    var fd = file.create("cimport-a.txt").unwrap()
    let _ = file.write(&mut fd, &body)
    file.close(fd)
    var wa: [u16; 32] = [0; 32]
    var wb: [u16; 32] = [0; 32]
    wide("cimport-a.txt", &mut wa)
    wide("cimport-b.txt", &mut wb)
    var pcalls: [u32; 1] = [0]
    let ok = CopyFileExW(&wa[0], &wb[0], progress, &mut pcalls, None, 0)
    let _ = sink.print(&mut out, "CopyFileExW: {}, its progress routine called: {}, the size it saw: {}\n", ok != 0,
        if pcalls[0] > 0 { "yes" } else { "no" }, TOTAL)
    if n == 5 && a[0] == 88 && k == 5 && f == 3 && ok != 0 && TOTAL == 100 { 0 } else { 1 }
}
