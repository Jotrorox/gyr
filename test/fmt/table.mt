// mote: check --logs --target attiny85
// The log table (docs/fmt.md §5) as mote build writes it beside the image
// (PROG.fmt): the soft UART's pin and baud (from the soft_tx call that
// claims the pin, at the logger's baud), then per log call its ID, level,
// source location, format string as written and argument types.
use fmt
use hal.uart

fn report(log: &mut fmt.Log<uart.SoftTx<19200>>, v: u32, ok: bool) {
    log.debug("v = {:x}, ok {}", v, ok)
}

fn main() -> never {
    var log = fmt.logger(uart.soft_tx(PB0, baud = 19200))
    log.trace("start")
    report(&mut log, 7, true)
    log.info("{{literal}} \t{} {}", 1 as i64, (-1) as i32)
    log.warn("w")
    log.error("{:b}", 0x81 as u8)
    loop {}
}
