// mote: ir
// A constant derived from DEVICE.clock follows the configured clock:
// hal.timer.tick's TICK, 256 x 64 cycles, is 992 969 ns at 16.5 MHz
// (16 384 000 000 000 / 16 500 000, rounded down; 16 384 000 at the
// factory 1 MHz). The delay stays a Duration here; the backend turns it
// into 165 cycles at 16.5 MHz (docs/avr.md §6.8).
use hal.timer
use hal.timer.tick

fn main() -> u32 {
    timer.delay(10.us())
    (tick.TICK / 1.ns()) as u32
}
