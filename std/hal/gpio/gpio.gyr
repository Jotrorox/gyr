// Pins as values: claim one with pin(), configure it once as an Output or
// an Input, and use it through that value (docs/avr.md, the HAL of Phase
// 1). The registers are the device prelude's (docs/manifest.md §1): the
// device manifest's PINB, DDRB and PORTB, so this module needs a device
// (--target NAME). Phase 1 drives port B, the only port of the ATtiny85.
//
// A pin is claimed by the #[claim] function pin(), once per program
// (docs/manifest.md §7); Gpio, Output and Input are affine, so a
// configured pin is used by one owner, and release() hands the Pin back.

use exec.event
use hal.device.{Edge, Pin, Pull}
use hal.gpio.edge as changes

// A claimed pin, not configured yet.
pub affine struct Gpio { pin: Pin }

// A pin driven by the program; mask is its bit in the port registers.
pub affine struct Output { pin: Pin, pub mask: u8 }

// A pin the program reads.
pub affine struct Input { pin: Pin, pub mask: u8 }

#[claim(p)]
pub fn pin(p: Pin) -> Gpio { Gpio { pin: p } }

fn mask_of(p: Pin) -> u8 { 1 << (p.bit & 7) }

// The pin as an output, driven low.
pub fn output(g: Gpio) -> Output {
    let Gpio { pin } = g
    let m = mask_of(pin)
    PORTB = PORTB & ~m
    DDRB = DDRB | m
    Output { pin: pin, mask: m }
}

// The pin as an input, pulled as the manifest's names say: input() floats,
// input(pullup) reads high until something pulls it low (doc.pdf:
// `gpio.pin(PB2).input(pullup)`).
pub fn input(g: Gpio, pull: Pull = Pull.Floating) -> Input {
    let Gpio { pin } = g
    let m = mask_of(pin)
    DDRB = DDRB & ~m
    if pull == Pull.Up { PORTB = PORTB | m } else { PORTB = PORTB & ~m }
    Input { pin: pin, mask: m }
}

// Writing a 1 to a PINB bit toggles the pin (the datasheet's "Toggling
// the Pin"): one write, no read.
pub fn toggle(o: &Output) { PINB = o.mask }

pub fn set_high(o: &Output) { PORTB = PORTB | o.mask }

pub fn set_low(o: &Output) { PORTB = PORTB & ~o.mask }

pub fn set(o: &Output, high: bool) {
    if high { set_high(o) } else { set_low(o) }
}

pub fn is_high(i: &Input) -> bool { PINB & i.mask != 0 }

pub fn is_low(i: &Input) -> bool { PINB & i.mask == 0 }

// On the micro executor: waits for a change of the pin (docs/exec.md §5),
// once its pin change interrupt is enabled (pcint.enable(btn), as in
// doc.pdf's Tier 0 example). A pin change interrupt senses any change and
// nothing else, so `e` can only be `change` here (#[sense],
// docs/manifest.md §9); test the level afterwards to act on one edge.
// Changes before the wait do not count. It is no level of its own: it is
// copied into the task that awaits it (docs/async.md §2.2).
#[sense(e, PCINT0)]
pub async fn edge(i: &Input, e: Edge = change) {
    changes.wanted()
    // PCINT0's waker slot (docs/exec.md §14.5): one for the port, since its
    // interrupt does not say which pin changed.
    event.register(&changes.EDGE)
    if event.exec_full() {
        loop {
            await event.pending()
            if event.fired(&changes.EDGE) { return }
            event.register(&changes.EDGE)
        }
    }
    loop {
        await event.pending()
        if event.changed() { return }
    }
}

// The closers: the pin back, as an input, unclaimed by its value.
pub fn release(o: Output) -> Pin {
    let Output { pin, mask } = o
    DDRB = DDRB & ~mask
    PORTB = PORTB & ~mask
    pin
}

pub fn close(i: Input) -> Pin {
    let Input { pin, mask } = i
    PORTB = PORTB & ~mask
    pin
}
