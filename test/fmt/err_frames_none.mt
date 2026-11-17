// mote: sim --target rp2040 --frames --until 1ms
// mote sim --frames (docs/fmt.md §6.1) reads the USB-Serial-JTAG console,
// else the log table's UART: the RP2040 has no such console, and a
// program without a log names no UART.
fn main() -> never { loop {} }
