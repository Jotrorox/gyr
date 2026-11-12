// Pins as values on a Cortex-M part (docs/exec.md §13): gpio.mt's
// interface on the RP2040's bank 0. A pin is claimed by pin(), once per
// program (docs/manifest.md §7), configured once as an Output or an Input,
// and used through that value; release() and close() hand the Pin back.
//
// The SIO drives and reads the pins through masks: GPIO_OUT, GPIO_OE and
// their set, clear and xor registers, so set_high, set_low and toggle are
// one store each and touch no other pin. Configuring a pin takes IO_BANK0
// and PADS_BANK0 out of reset (the HAL takes a block out of reset where it
// uses it, and only there), selects the SIO function in the pin's
// GPIOn_CTRL and its pulls in its PADS_BANK0 register; for a pin known at
// compile time the 30-way choice of register folds to one store.

use exec.event
use hal.device.{Edge, Pin, Pull}
use hal.gpio.edge as changes

// A claimed pin, not configured yet.
pub affine struct Gpio { pin: Pin }

// A pin driven by the program; mask is its bit in the SIO registers.
pub affine struct Output { pin: Pin, pub mask: u32 }

// A pin the program reads; bit is its number in bank 0 (hal.pcint).
pub affine struct Input { pin: Pin, pub mask: u32, pub bit: u8 }

#[claim(p)]
pub fn pin(p: Pin) -> Gpio { Gpio { pin: p } }

fn mask_of(p: Pin) -> u32 { 1 << (p.bit & 31) }

// IO_BANK0 and PADS_BANK0 out of reset (their bits of RESETS_RESET are the
// manifest's BANKS_RESET: 5 and 8 on the RP2040, 6 and 9 on the RP2350): a
// store each to the clear alias, then the wait for both.
pub fn banks_on() {
    RESETS_RESET.io_bank0 = 0
    RESETS_RESET.pads_bank0 = 0
    while RESETS_RESET_DONE as u32 & BANKS_RESET != BANKS_RESET {}
}

// The pin's function (GPIOn_CTRL, its overrides cleared): 5 the SIO, 2 a
// UART, 6 + B PIO block B, 0x1F none. Where the manifest's pads start
// isolated (PAD_ISO, the RP2350), a peripheral's pin gets its pad too:
// input on, no pull, the isolation off (input() and output() set the
// SIO's themselves).
pub fn function(bit: u8, f: u32) {
    if f != 5 {
        if PAD_ISO { pad_v(bit, 0x52) }
    }
    match bit {
        0 => { IO_BANK0_GPIO0_CTRL = f }
        1 => { IO_BANK0_GPIO1_CTRL = f }
        2 => { IO_BANK0_GPIO2_CTRL = f }
        3 => { IO_BANK0_GPIO3_CTRL = f }
        4 => { IO_BANK0_GPIO4_CTRL = f }
        5 => { IO_BANK0_GPIO5_CTRL = f }
        6 => { IO_BANK0_GPIO6_CTRL = f }
        7 => { IO_BANK0_GPIO7_CTRL = f }
        8 => { IO_BANK0_GPIO8_CTRL = f }
        9 => { IO_BANK0_GPIO9_CTRL = f }
        10 => { IO_BANK0_GPIO10_CTRL = f }
        11 => { IO_BANK0_GPIO11_CTRL = f }
        12 => { IO_BANK0_GPIO12_CTRL = f }
        13 => { IO_BANK0_GPIO13_CTRL = f }
        14 => { IO_BANK0_GPIO14_CTRL = f }
        15 => { IO_BANK0_GPIO15_CTRL = f }
        16 => { IO_BANK0_GPIO16_CTRL = f }
        17 => { IO_BANK0_GPIO17_CTRL = f }
        18 => { IO_BANK0_GPIO18_CTRL = f }
        19 => { IO_BANK0_GPIO19_CTRL = f }
        20 => { IO_BANK0_GPIO20_CTRL = f }
        21 => { IO_BANK0_GPIO21_CTRL = f }
        22 => { IO_BANK0_GPIO22_CTRL = f }
        23 => { IO_BANK0_GPIO23_CTRL = f }
        24 => { IO_BANK0_GPIO24_CTRL = f }
        25 => { IO_BANK0_GPIO25_CTRL = f }
        26 => { IO_BANK0_GPIO26_CTRL = f }
        27 => { IO_BANK0_GPIO27_CTRL = f }
        28 => { IO_BANK0_GPIO28_CTRL = f }
        29 => { IO_BANK0_GPIO29_CTRL = f }
        _ => {}
    }
}

// The pin's pad: 0x52 with the input on, 4 mA, the Schmitt trigger, and
// the pulls of `pull` (pue bit 3, pde bit 2; the reset value 0x56 pulls
// down).
fn pad(bit: u8, pull: Pull) {
    let v: u32 = 0x52 | (if pull == Pull.Up { 8 } else if pull == Pull.Down { 4 } else { 0 })
    match bit {
        0 => { PADS_BANK0_GPIO0 = v }
        1 => { PADS_BANK0_GPIO1 = v }
        2 => { PADS_BANK0_GPIO2 = v }
        3 => { PADS_BANK0_GPIO3 = v }
        4 => { PADS_BANK0_GPIO4 = v }
        5 => { PADS_BANK0_GPIO5 = v }
        6 => { PADS_BANK0_GPIO6 = v }
        7 => { PADS_BANK0_GPIO7 = v }
        8 => { PADS_BANK0_GPIO8 = v }
        9 => { PADS_BANK0_GPIO9 = v }
        10 => { PADS_BANK0_GPIO10 = v }
        11 => { PADS_BANK0_GPIO11 = v }
        12 => { PADS_BANK0_GPIO12 = v }
        13 => { PADS_BANK0_GPIO13 = v }
        14 => { PADS_BANK0_GPIO14 = v }
        15 => { PADS_BANK0_GPIO15 = v }
        16 => { PADS_BANK0_GPIO16 = v }
        17 => { PADS_BANK0_GPIO17 = v }
        18 => { PADS_BANK0_GPIO18 = v }
        19 => { PADS_BANK0_GPIO19 = v }
        20 => { PADS_BANK0_GPIO20 = v }
        21 => { PADS_BANK0_GPIO21 = v }
        22 => { PADS_BANK0_GPIO22 = v }
        23 => { PADS_BANK0_GPIO23 = v }
        24 => { PADS_BANK0_GPIO24 = v }
        25 => { PADS_BANK0_GPIO25 = v }
        26 => { PADS_BANK0_GPIO26 = v }
        27 => { PADS_BANK0_GPIO27 = v }
        28 => { PADS_BANK0_GPIO28 = v }
        29 => { PADS_BANK0_GPIO29 = v }
        _ => {}
    }
}

// A pin a program drives or reads through the SIO (the cpu engine,
// docs/program.md §17.6): the SIO's function and, where the pads start
// isolated (PAD_ISO), the pad function() gives a peripheral's pin.
pub fn sio(bit: u8) {
    if PAD_ISO { pad_v(bit, 0x52) }
    function(bit, 5)
}

// A pad register written whole: the isolated pads of PAD_ISO (0x52: the
// input on, 4 mA, the Schmitt trigger, no pull, the isolation off).
fn pad_v(bit: u8, v: u32) {
    match bit {
        0 => { PADS_BANK0_GPIO0 = v }
        1 => { PADS_BANK0_GPIO1 = v }
        2 => { PADS_BANK0_GPIO2 = v }
        3 => { PADS_BANK0_GPIO3 = v }
        4 => { PADS_BANK0_GPIO4 = v }
        5 => { PADS_BANK0_GPIO5 = v }
        6 => { PADS_BANK0_GPIO6 = v }
        7 => { PADS_BANK0_GPIO7 = v }
        8 => { PADS_BANK0_GPIO8 = v }
        9 => { PADS_BANK0_GPIO9 = v }
        10 => { PADS_BANK0_GPIO10 = v }
        11 => { PADS_BANK0_GPIO11 = v }
        12 => { PADS_BANK0_GPIO12 = v }
        13 => { PADS_BANK0_GPIO13 = v }
        14 => { PADS_BANK0_GPIO14 = v }
        15 => { PADS_BANK0_GPIO15 = v }
        16 => { PADS_BANK0_GPIO16 = v }
        17 => { PADS_BANK0_GPIO17 = v }
        18 => { PADS_BANK0_GPIO18 = v }
        19 => { PADS_BANK0_GPIO19 = v }
        20 => { PADS_BANK0_GPIO20 = v }
        21 => { PADS_BANK0_GPIO21 = v }
        22 => { PADS_BANK0_GPIO22 = v }
        23 => { PADS_BANK0_GPIO23 = v }
        24 => { PADS_BANK0_GPIO24 = v }
        25 => { PADS_BANK0_GPIO25 = v }
        26 => { PADS_BANK0_GPIO26 = v }
        27 => { PADS_BANK0_GPIO27 = v }
        28 => { PADS_BANK0_GPIO28 = v }
        29 => { PADS_BANK0_GPIO29 = v }
        _ => {}
    }
}

// The pin as an output, driven low.
pub fn output(g: Gpio) -> Output {
    let Gpio { pin } = g
    let m = mask_of(pin)
    banks_on()
    SIO_GPIO_OUT_CLR = m
    SIO_GPIO_OE_SET = m
    if PAD_ISO { pad_v(pin.bit, 0x52) }   // the RP2350's pads start isolated
    function(pin.bit, 5)
    Output { pin: pin, mask: m }
}

// The pin as an input, pulled as the manifest's names say: input() floats,
// input(pullup) reads high until something pulls it low.
pub fn input(g: Gpio, pull: Pull = Pull.Floating) -> Input {
    let Gpio { pin } = g
    let m = mask_of(pin)
    banks_on()
    SIO_GPIO_OE_CLR = m
    pad(pin.bit, pull)
    function(pin.bit, 5)
    Input { pin: pin, mask: m, bit: pin.bit }
}

// The SIO's xor register flips the pin: one store, no read.
pub fn toggle(o: &Output) { SIO_GPIO_OUT_XOR = o.mask }

pub fn set_high(o: &Output) { SIO_GPIO_OUT_SET = o.mask }

pub fn set_low(o: &Output) { SIO_GPIO_OUT_CLR = o.mask }

pub fn set(o: &Output, high: bool) {
    if high { set_high(o) } else { set_low(o) }
}

pub fn is_high(i: &Input) -> bool { SIO_GPIO_IN as u32 & i.mask != 0 }

pub fn is_low(i: &Input) -> bool { SIO_GPIO_IN as u32 & i.mask == 0 }

// On the micro executor: waits for an edge of a pin whose interrupt
// pcint.enable turned on (docs/exec.md §5, §13). Bank 0 senses either edge
// or a level, so `e` may be any Edge (#[sense]); hal.pcint arms what the
// program asked for there. Changes before the wait do not count. It is no
// level of its own: it is copied into the task that awaits it.
#[sense(e, IO_IRQ_BANK0)]
pub async fn edge(i: &Input, e: Edge = change) {
    changes.wanted()
    // The pin's waker slot (docs/exec.md §14.5): the full executor wakes
    // this task alone on its edges; the two-waiters check reads it on
    // either executor.
    event.register(&changes.EDGES[i.bit & 31])
    if event.exec_full() {
        loop {
            await event.pending()
            if event.fired(&changes.EDGES[i.bit & 31]) { return }
            event.register(&changes.EDGES[i.bit & 31])
        }
    }
    loop {
        await event.pending()
        if event.changed() { return }
    }
}

// The closers: the pin back, as an input with the reset's pad, unclaimed
// by its value.
pub fn release(o: Output) -> Pin {
    let Output { pin, mask } = o
    SIO_GPIO_OE_CLR = mask
    SIO_GPIO_OUT_CLR = mask
    pin
}

pub fn close(i: Input) -> Pin {
    let Input { pin, mask, bit } = i
    pad(bit, Pull.Down)
    pin
}
