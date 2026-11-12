// Deferred logging (doc.pdf: "Format strings stay on the host; the device
// sends a 2-byte ID + args"; docs/fmt.md). A program makes one logger from
// a byte sink and logs through it:
//
//     var log = fmt.logger(uart.soft_tx(PB2, baud = 9600))
//     log.info("t = {} ms, count {}", t, count)
//
// The compiler gives each log call's format string an ID, writes the
// table of IDs (format string, level, argument types, source location,
// and the soft UART's pin and baud) beside the image as PROG.fmt, and
// makes the call send the ID, low byte first, then each argument's bytes
// in wire layout (little-endian). The format string never reaches the
// part. `mote sim` and `mote flash --monitor` decode the stream with the
// table.

use hal.traits.UartTx

// The logger: the sink it writes records to.
pub affine struct Log<T: UartTx> { tx: T }

pub fn logger<T: UartTx>(tx: T) -> Log<T> { Log { tx: tx } }

// The sink back.
pub fn close<T: UartTx>(l: Log<T>) -> T {
    let Log { tx } = l
    tx
}

// The levels. Each is #[format]: a call `log.info("…", args…)` is not a
// call of this function but the record the checker makes of it: start,
// then one put_* per argument (docs/fmt.md §3). The bodies never run.
#[format] pub fn trace<T: UartTx>(l: &mut Log<T>) {}
#[format] pub fn debug<T: UartTx>(l: &mut Log<T>) {}
#[format] pub fn info<T: UartTx>(l: &mut Log<T>) {}
#[format] pub fn warn<T: UartTx>(l: &mut Log<T>) {}
#[format] pub fn error<T: UartTx>(l: &mut Log<T>) {}

// A record's ID, low byte first.
pub fn start<T: UartTx>(l: &mut Log<T>, id: u16) { put_u16(l, id) }

// The arguments in wire layout: little-endian, bool as 0 or 1. The sink's
// write is async (hal.traits.UartTx); a soft UART's never suspends, so
// .block() on it is the plain call (docs/async.md §10).
pub fn put_u8<T: UartTx>(l: &mut Log<T>, v: u8) { l.tx.write(v).block() }

pub fn put_u16<T: UartTx>(l: &mut Log<T>, v: u16) {
    put_u8(l, v as u8)
    put_u8(l, (v >> 8) as u8)
}

pub fn put_u32<T: UartTx>(l: &mut Log<T>, v: u32) {
    put_u16(l, v as u16)
    put_u16(l, (v >> 16) as u16)
}

pub fn put_u64<T: UartTx>(l: &mut Log<T>, v: u64) {
    put_u32(l, v as u32)
    put_u32(l, (v >> 32) as u32)
}

pub fn put_i8<T: UartTx>(l: &mut Log<T>, v: i8) { put_u8(l, v as u8) }
pub fn put_i16<T: UartTx>(l: &mut Log<T>, v: i16) { put_u16(l, v as u16) }
pub fn put_i32<T: UartTx>(l: &mut Log<T>, v: i32) { put_u32(l, v as u32) }
pub fn put_i64<T: UartTx>(l: &mut Log<T>, v: i64) { put_u64(l, v as u64) }

pub fn put_bool<T: UartTx>(l: &mut Log<T>, v: bool) {
    if v { put_u8(l, 1) } else { put_u8(l, 0) }
}
