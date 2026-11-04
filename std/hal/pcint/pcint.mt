// Pin change interrupts (doc.pdf, "Interrupts and signals"): the
// ATtiny85's PCINT0 fires on any change of a pin enabled in PCMSK, so it
// cannot be asked for one edge. The manifest says so (INTERRUPTS: PCINT0
// senses `change` only), and #[sense] makes `pcint.enable(btn, edge =
// falling)` a compile error that suggests `pcint.enable(btn)` and a
// level test (docs/manifest.md §9).

use hal.device.Edge
use hal.devices.attiny85.{GIMSK, PCMSK}
use hal.gpio.Input

// The pin's changes raise PCINT0 (its handler is the program's, or
// pin.edge's on the micro executor). This module is written for the
// ATtiny85 (GIMSK, PCMSK).
#[sense(edge, PCINT0)]
pub fn enable(i: &Input, edge: Edge = change) {
    PCMSK = PCMSK | i.mask
    GIMSK.pcie = 1
}

// The pin's changes no longer raise PCINT0.
pub fn disable(i: &Input) {
    PCMSK = PCMSK & ~i.mask
}
