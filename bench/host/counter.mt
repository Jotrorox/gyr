// bench/counter.mt on a host (bench/size.sh's AArch64 column): the 5-bit
// counter's output port is a byte on stdout, 0x40 | (n & 0x1F), one step a
// write for 40 steps, as bench/c/host/counter.c.
use hal.host.{fd_from_raw, fd_into_raw, STDOUT_RAW}

fn main() -> u8 {
    let out = fd_from_raw(STDOUT_RAW)
    var n: u32 = 0
    var port: [u8; 1] = [0]
    for i in 0..40 {
        port[0] = (0x40 | (n & 0x1F)) as u8
        let _ = sys_write(&out, &port)
        n = n +% 1
    }
    let _ = fd_into_raw(out)
    0
}
