// bench/uart.mt on a host (bench/size.sh's AArch64 column): the soft
// UART's line is a byte on stdout, '0' low and '1' high, one write a bit:
// "Hello, world!\n" framed 8N1, a start bit, eight data bits from the
// lowest, a stop bit, as bench/c/host/uart.c.
use hal.host.{fd_from_raw, fd_into_raw, Fd, STDOUT_RAW}

fn line(tx: &Fd, high: bool) {
    let _ = sys_write(tx, if high { "1" } else { "0" })
}

fn send(tx: &Fd, b: u8) {
    line(tx, false)
    var x = b
    for i in 0..8 {
        line(tx, x & 1 != 0)
        x = x >> 1
    }
    line(tx, true)
}

fn main() -> u8 {
    let tx = fd_from_raw(STDOUT_RAW)
    line(&tx, true)
    for b in "Hello, world!\n" {
        send(&tx, b)
    }
    let _ = fd_into_raw(tx)
    0
}
