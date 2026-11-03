// mote: check --std ../../std
// A program that names no device: #[isr] vectors are checked only once a
// device is loaded (test_manifest loads this file with --target attiny85
// and with --target atmega328p, where both vectors exist), and pins are
// claimed through hal.device.Pin whatever the part.
use hal.device.Pin

#[claim(p)]
fn output(p: Pin) -> u8 { p.bit }

#[isr(TIMER0_OVF)]
fn tick() {}

#[isr(PCINT0)]
fn changed() {}
