// mote: check
// The module of test/lsp/proj: the LED, claimed and flashed.
use hal.gpio
use hal.gpio.Output
use hal.device.Pin

#[claim(p)]
pub fn claim(p: Pin) -> Output { gpio.pin(p).output() }

pub fn flash(o: &Output) { o.toggle() }
