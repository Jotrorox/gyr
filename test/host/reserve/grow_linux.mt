// mote: check --host linux-aarch64
// A data stack grown to 100 MiB shows that much resident and no more
// (docs/host.md §13.1, Phase 4 task 73): its reservation is 256 MiB of
// address space (the manifest's data_stack, MAP_NORESERVE), and only the
// pages the pushes touch are committed. The program reads its own
// /proc/self/status, which test/host/reserve/run.sh's shell opens for it
// as fd 3 before it execs the program (`exec 3</proc/self/status; exec
// grow_linux`: the same process, so the file is the program's own; std.os
// opens no file on Linux before task 74), and checks VmRSS within 100 MiB
// and 100 MiB + 4 MiB, and VmSize above the reservation. Its status says
// which failed.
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

// The number after the line that starts with key, as status writes it
// ("VmRSS:\t  102528 kB"), or 0.
fn field(st: &[u8], key: &[u8]) -> u64 {
    var i: usize = 0
    while i + key.len() <= st.len() {
        if i == 0 || st[i - 1] == 10 {
            var j: usize = 0
            while j < key.len() && st[i + j] == key[j] { j = j + 1 }
            if j == key.len() {
                var k = i + j
                var v: u64 = 0
                while k < st.len() && (st[k] == 32 || st[k] == 9) { k = k + 1 }
                while k < st.len() && st[k] >= 48 && st[k] <= 57 {
                    v = v * 10 + (st[k] - 48) as u64
                    k = k + 1
                }
                return v
            }
        }
        i = i + 1
    }
    0
}

fn main() -> u8 {
    var xs: [u64; >..] = []
    var i: u64 = 0
    while i < PUSHES {
        xs.push(i)
        i = i + 1
    }
    var st: [u8; 4096] = [0; 4096]
    let f = fd_from_raw(3)
    let got = match sys_pread64(&f, &mut st, 0) {
        Ok(n) => n,
        Err(_) => 0,
    }
    let _ = fd_into_raw(f)
    let rss = field(&st[0..got], "VmRSS:") * 1024
    let size = field(&st[0..got], "VmSize:") * 1024
    put("grown: ")
    put_num(xs.len() as u64 * 8)
    put(" bytes on data stack 0; VmRSS ")
    put_num(rss)
    put(" bytes, VmSize ")
    put_num(size)
    put(" bytes\n")
    if xs[xs.len() - 1] != PUSHES - 1 { return 1 }
    if rss < 100 * MIB || rss > 104 * MIB { return 2 }
    if size < 256 * MIB { return 3 }
    0
}
