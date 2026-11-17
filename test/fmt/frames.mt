// mote: flash --target attiny85 --dry-run --monitor --frames --port frames.capture
// The monitor with --frames (docs/fmt.md §6.1) on a capture made by hand
// from docs/bytes.md §7's definitions: a text line ended by a zero
// (dropped: its first byte, '#', is a COBS code longer than the line),
// then Samples as this program frames them, seq 1 at 21.5 degrees C, seq
// 2 at 21.75 with one byte changed (its CRC-8 does not check: dropped),
// and seq 3 at -10.25 (q<8,8> 0xF5C0, little-endian). Times are the
// bytes' places at 115200 baud, a frame stream's default (docs/flash.md
// §6).
use hal.uart
use std.bytes

struct Sample wire { seq: u16, temp: q<8, 8>, node: [u8; ..8] }

fn main() -> never {
    var tx = uart.soft_tx(PB2, baud = 9600)
    var seq: u16 = 1
    loop {
        let s = Sample { seq: seq, temp: 21.5, node: "roof" }
        for b in bytes.frame(s.to_bytes()) { tx.write(b).block() }
        seq +%= 1
    }
}
