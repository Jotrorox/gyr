// mote: check --host windows-x86_64
// A frame of more than a page (docs/windows.md §4.5): Windows grows a
// stack only through the guard page below what it has committed, so
// fill's 64 KB of locals are touched a page at a time by its prologue's
// probe before rsp moves. Without the probe the first store skips the
// guard page and the process ends silently with an access violation (the
// kernel cannot push the exception's frame into the same uncommitted
// pages): os.sys's start_process, whose command lines are 24 KB of
// locals, did so in test/os/windows/proj until the probe. test/windows/
// run.sh lists the probe and runs it.
use os.stdio
use std.fmt

fn fill(seed: u8) -> u32 {
    var big: [u8; 65536] = [0; 65536]
    var i: usize = 0
    while i < 65536 {
        big[i] = seed +% (i as u8)
        i += 1
    }
    var s: u32 = 0
    i = 0
    while i < 65536 {
        s += big[i] as u32
        i += 4096
    }
    s
}

fn main() -> u8 {
    var b: [u8; 48] = [0; 48]
    let n = fmt.write(&mut b, "probed: {}\n", fill(3)).unwrap()
    stdio.out(&b[0..n])
    0
}
