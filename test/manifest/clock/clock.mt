// mote: check --manifest
// The part comes from [target] device, and its clock from mote.toml:
// DEVICE.clock is 16 500 000 Hz, not the manifest's factory 1 MHz, and so
// is everything derived from it (hal.timer.tick's TICK, the delays, the
// soft UART's bit time, mote timing, the simulator's time base).
fn main() -> never { loop {} }
