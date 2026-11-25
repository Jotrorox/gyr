// bench/blink.mt on a host (bench/size.sh's AArch64 column, Phase 4 task
// 79): the LED is a byte on stdout, '1' on and '0' off, toggled eight times
// with no delay (a host has no LED and no timer here), as
// bench/c/host/blink.c.
use hal.host.{fd_from_raw, fd_into_raw, STDOUT_RAW}

fn main() -> u8 {
    let out = fd_from_raw(STDOUT_RAW)
    var on = false
    for i in 0..8 {
        on = !on
        let _ = sys_write(&out, if on { "1" } else { "0" })
    }
    let _ = fd_into_raw(out)
    0
}
