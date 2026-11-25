// bench/debounce.mt on a host (bench/size.sh's AArch64 column): the
// button's level is a byte read from stdin ('0' pressed, as the pulled-up
// pin reads low), the LED a byte on stdout. A press is the next sample low
// too (the 20 ms delay's place); it toggles the LED, then the samples are
// read until the button is let go. Ends at the end of stdin, as
// bench/c/host/debounce.c.
use hal.host.{fd_from_raw, fd_into_raw, Fd, STDIN_RAW, STDOUT_RAW}

// the next sample: 1 pressed, 0 released, 2 at the end of stdin
fn sample(inp: &Fd) -> u8 {
    var b: [u8; 1] = [0]
    match sys_read(inp, &mut b) {
        Ok(n) => if n == 0 { 2 } else if b[0] == 0x30 { 1 } else { 0 },
        Err(_) => 2,
    }
}

fn main() -> u8 {
    let inp = fd_from_raw(STDIN_RAW)
    let out = fd_from_raw(STDOUT_RAW)
    var on = false
    var s = sample(&inp)
    while s != 2 {
        if s == 1 {
            s = sample(&inp)
            if s == 1 {
                on = !on
                let _ = sys_write(&out, if on { "1" } else { "0" })
                while s == 1 {
                    s = sample(&inp)
                }
            }
        } else {
            s = sample(&inp)
        }
    }
    let _ = fd_into_raw(inp)
    let _ = fd_into_raw(out)
    0
}
