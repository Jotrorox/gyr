// Pin change interrupts (doc.pdf, "Interrupts and signals") on the pins of
// port B, which raise PCINT0 on any change of a pin enabled for it: on the
// ATtiny85 (PCMSK, GIMSK) and the ATmega328P (PCMSK0, PCICR) alike, each
// manifest saying how (its pcint_on and pcint_off). PCINT0 cannot be
// asked for one edge. The manifest says so (INTERRUPTS: PCINT0 senses
// `change` only), and #[sense] makes `pcint.enable(btn, edge = falling)`
// a compile error that suggests `pcint.enable(btn)` and a level test
// (docs/manifest.md §9).

use hal.device.Edge
use hal.gpio.Input

// The pin's changes raise PCINT0 (its handler is the program's, or
// pin.edge's on the micro executor).
#[sense(edge, PCINT0)]
pub fn enable(i: &Input, edge: Edge = change) { pcint_on(i.mask) }

// The pin's changes no longer raise PCINT0.
pub fn disable(i: &Input) { pcint_off(i.mask) }
