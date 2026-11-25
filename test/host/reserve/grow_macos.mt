// mote: check --host macos-aarch64
// A data stack grown to 100 MiB shows that much resident and no more
// (docs/host.md §13.1, Phase 4 task 73): its reservation is 256 MiB of
// address space (the manifest's data_stack, MAP_NORESERVE), and only the
// pages the pushes touch are committed. macOS has no /proc: the program
// reads its peak resident set from getrusage (ru_maxrss, in bytes on
// Darwin) and checks it within 100 MiB and 100 MiB + 4 MiB. Its status
// says which failed.
use hal.host.{fd_from_raw, fd_into_raw}

const MIB: u64 = 1048576
const PUSHES: u64 = 100 * MIB / 8

fn put(s: &[u8]) {
    let out = fd_from_raw(1)
    let _ = sys_write(&out, s)
    let _ = fd_into_raw(out)
}

fn put_num(v: u64) {
    var d: [u8; 20] = [0; 20]
    var n: usize = 0
    var x = v
    loop {
        d[19 - n] = (x % 10) as u8 + 48
        n = n + 1
        x = x / 10
        if x == 0 { break }
    }
    put(&d[20 - n..20])
}

fn main() -> u8 {
    var xs: [u64; >..] = []
    var i: u64 = 0
    while i < PUSHES {
        xs.push(i)
        i = i + 1
    }
    var ru = Rusage { utime_sec: 0, utime_usec: 0, stime_sec: 0, stime_usec: 0, rest: [0; 14] }
    let _ = sys_getrusage(0, &mut ru)
    let rss = ru.rest[0] as u64
    put("grown: ")
    put_num(xs.len() as u64 * 8)
    put(" bytes on data stack 0; ru_maxrss ")
    put_num(rss)
    put(" bytes\n")
    if xs[xs.len() - 1] != PUSHES - 1 { return 1 }
    if rss < 100 * MIB || rss > 104 * MIB { return 2 }
    0
}
