// Pins as values on an ESP part (docs/manifest.md §24.6): gpio.mt's interface
// on the ESP32-C3's GPIO matrix and IO MUX. A pin is claimed by pin(),
// once per program (docs/manifest.md §7), configured once as an Output or
// an Input, and used through that value; release() and close() hand the
// Pin back.
//
// GPIO_OUT and GPIO_ENABLE have set (W1TS) and clear (W1TC) registers, so
// set_high, set_low and enabling a pin are one store each and touch no
// other pin; the C3 has no xor register, so toggle reads GPIO_OUT first.
// Configuring a pin selects function 1 (the GPIO matrix) in its IO MUX
// register with the input and the pulls it wants, and the matrix's simple
// GPIO output (signal 128, its enable from GPIO_ENABLE) in its
// FUNCn_OUT_SEL_CFG; for a pin known at compile time the 22-way choice of
// register folds to one store. edge waits for a pin interrupt hal.pcint
// turned on, on the GPIO source the startup routes (docs/rv32.md §4.1).

use exec.event
use hal.device.{Edge, Pin, Pull}
use hal.gpio.edge as changes

// A claimed pin, not configured yet.
pub affine struct Gpio { pin: Pin }

// A pin driven by the program; mask is its bit in GPIO_OUT and GPIO_ENABLE.
pub affine struct Output { pin: Pin, pub mask: u32 }

// A pin the program reads; bit is its number.
pub affine struct Input { pin: Pin, pub mask: u32, pub bit: u8 }

#[claim(p)]
pub fn pin(p: Pin) -> Gpio { Gpio { pin: p } }

fn mask_of(p: Pin) -> u32 { 1 << (p.bit & 31) }

// The pin's IO MUX register written whole (the C3's IO_MUX_GPIOn): mcu_sel
// bits 12..14 the function, fun_ie bit 9 the input, fun_wpu bit 8 and
// fun_wpd bit 7 the pulls, fun_drv bits 10..11 the drive strength (2:
// 20 mA, the reset's).
pub fn iomux(bit: u8, v: u32) {
    match bit {
        0 => { IO_MUX_GPIO0 = v }
        1 => { IO_MUX_GPIO1 = v }
        2 => { IO_MUX_GPIO2 = v }
        3 => { IO_MUX_GPIO3 = v }
        4 => { IO_MUX_GPIO4 = v }
        5 => { IO_MUX_GPIO5 = v }
        6 => { IO_MUX_GPIO6 = v }
        7 => { IO_MUX_GPIO7 = v }
        8 => { IO_MUX_GPIO8 = v }
        9 => { IO_MUX_GPIO9 = v }
        10 => { IO_MUX_GPIO10 = v }
        11 => { IO_MUX_GPIO11 = v }
        12 => { IO_MUX_GPIO12 = v }
        13 => { IO_MUX_GPIO13 = v }
        14 => { IO_MUX_GPIO14 = v }
        15 => { IO_MUX_GPIO15 = v }
        16 => { IO_MUX_GPIO16 = v }
        17 => { IO_MUX_GPIO17 = v }
        18 => { IO_MUX_GPIO18 = v }
        19 => { IO_MUX_GPIO19 = v }
        20 => { IO_MUX_GPIO20 = v }
        21 => { IO_MUX_GPIO21 = v }
        _ => {}
    }
}

// Function 1 (the GPIO matrix) with the input on and the pulls of `pull`.
pub fn matrix(bit: u8, pull: Pull) {
    let p: u32 = if pull == Pull.Up { 1 << 8 } else if pull == Pull.Down { 1 << 7 } else { 0 }
    iomux(bit, 1 << 12 | 2 << 10 | 1 << 9 | p)
}

// What drives the pin through the matrix (its FUNCn_OUT_SEL_CFG): out_sel
// bits 0..7 the signal, 128 the GPIO's own output; oen_sel bit 9 takes the
// output enable from GPIO_ENABLE rather than from the peripheral.
pub fn out_sel(bit: u8, v: u32) {
    match bit {
        0 => { GPIO_FUNC0_OUT_SEL_CFG = v }
        1 => { GPIO_FUNC1_OUT_SEL_CFG = v }
        2 => { GPIO_FUNC2_OUT_SEL_CFG = v }
        3 => { GPIO_FUNC3_OUT_SEL_CFG = v }
        4 => { GPIO_FUNC4_OUT_SEL_CFG = v }
        5 => { GPIO_FUNC5_OUT_SEL_CFG = v }
        6 => { GPIO_FUNC6_OUT_SEL_CFG = v }
        7 => { GPIO_FUNC7_OUT_SEL_CFG = v }
        8 => { GPIO_FUNC8_OUT_SEL_CFG = v }
        9 => { GPIO_FUNC9_OUT_SEL_CFG = v }
        10 => { GPIO_FUNC10_OUT_SEL_CFG = v }
        11 => { GPIO_FUNC11_OUT_SEL_CFG = v }
        12 => { GPIO_FUNC12_OUT_SEL_CFG = v }
        13 => { GPIO_FUNC13_OUT_SEL_CFG = v }
        14 => { GPIO_FUNC14_OUT_SEL_CFG = v }
        15 => { GPIO_FUNC15_OUT_SEL_CFG = v }
        16 => { GPIO_FUNC16_OUT_SEL_CFG = v }
        17 => { GPIO_FUNC17_OUT_SEL_CFG = v }
        18 => { GPIO_FUNC18_OUT_SEL_CFG = v }
        19 => { GPIO_FUNC19_OUT_SEL_CFG = v }
        20 => { GPIO_FUNC20_OUT_SEL_CFG = v }
        21 => { GPIO_FUNC21_OUT_SEL_CFG = v }
        _ => {}
    }
}

// The pin's GPIO_PINn register: pad_driver bit 2 makes the pad open drain
// (I2C's), int_type bits 7..9 and int_ena bits 13..17 its interrupt.
pub fn pad(bit: u8, v: u32) {
    match bit {
        0 => { GPIO_PIN0 = v }
        1 => { GPIO_PIN1 = v }
        2 => { GPIO_PIN2 = v }
        3 => { GPIO_PIN3 = v }
        4 => { GPIO_PIN4 = v }
        5 => { GPIO_PIN5 = v }
        6 => { GPIO_PIN6 = v }
        7 => { GPIO_PIN7 = v }
        8 => { GPIO_PIN8 = v }
        9 => { GPIO_PIN9 = v }
        10 => { GPIO_PIN10 = v }
        11 => { GPIO_PIN11 = v }
        12 => { GPIO_PIN12 = v }
        13 => { GPIO_PIN13 = v }
        14 => { GPIO_PIN14 = v }
        15 => { GPIO_PIN15 = v }
        16 => { GPIO_PIN16 = v }
        17 => { GPIO_PIN17 = v }
        18 => { GPIO_PIN18 = v }
        19 => { GPIO_PIN19 = v }
        20 => { GPIO_PIN20 = v }
        21 => { GPIO_PIN21 = v }
        _ => {}
    }
}

// The pin as an output, driven low.
pub fn output(g: Gpio) -> Output {
    let Gpio { pin } = g
    let m = mask_of(pin)
    GPIO_OUT_W1TC = m
    out_sel(pin.bit, 128 | 1 << 9)
    matrix(pin.bit, Pull.Floating)
    GPIO_ENABLE_W1TS = m
    Output { pin: pin, mask: m }
}

// The pin as an input, pulled as the manifest's names say: input() floats,
// input(pullup) reads high until something pulls it low.
pub fn input(g: Gpio, pull: Pull = Pull.Floating) -> Input {
    let Gpio { pin } = g
    let m = mask_of(pin)
    GPIO_ENABLE_W1TC = m
    matrix(pin.bit, pull)
    Input { pin: pin, mask: m, bit: pin.bit }
}

pub fn toggle(o: &Output) {
    if GPIO_OUT as u32 & o.mask != 0 { GPIO_OUT_W1TC = o.mask } else { GPIO_OUT_W1TS = o.mask }
}

pub fn set_high(o: &Output) { GPIO_OUT_W1TS = o.mask }

pub fn set_low(o: &Output) { GPIO_OUT_W1TC = o.mask }

pub fn set(o: &Output, high: bool) {
    if high { set_high(o) } else { set_low(o) }
}

pub fn is_high(i: &Input) -> bool { GPIO_IN as u32 & i.mask != 0 }

pub fn is_low(i: &Input) -> bool { GPIO_IN as u32 & i.mask == 0 }

// Waits for an edge of a pin whose interrupt pcint.enable turned on
// (docs/exec.md §5, §13): every pin senses either edge or the low level on
// the source GPIO, so `e` may be any Edge (#[sense]). Changes before the
// wait do not count. It is no level of its own: it is copied into the task
// that awaits it.
#[sense(e, GPIO)]
pub async fn edge(i: &Input, e: Edge = change) {
    changes.wanted()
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

// The closers: the pin back, undriven, as the reset leaves it (function 1
// with the input on and pulled up), unclaimed by its value.
pub fn release(o: Output) -> Pin {
    let Output { pin, mask } = o
    GPIO_ENABLE_W1TC = mask
    GPIO_OUT_W1TC = mask
    pin
}

pub fn close(i: Input) -> Pin {
    let Input { pin, mask, bit } = i
    matrix(bit, Pull.Up)
    pin
}
