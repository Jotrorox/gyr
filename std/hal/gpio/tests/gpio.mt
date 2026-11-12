// hal.gpio on the RP2040 under mote test (docs/exec.md §13): an output
// takes IO_BANK0 and PADS_BANK0 out of reset, selects the SIO in its
// GPIOn_CTRL and drives low; toggle, set_high and set_low are the SIO's
// xor, set and clear registers; an input's pad gets the pulls asked for,
// and the simulator's pads pull the floating pin to them.
use hal.gpio

fn out_bit(n: u32) -> bool { SIO_GPIO_OUT as u32 & (1 << n) != 0 }

#[test]
fn output_starts_low_and_toggles() {
    let led = gpio.pin(GPIO25).output()
    assert(RESETS_RESET_DONE.io_bank0 == 1 && RESETS_RESET_DONE.pads_bank0 == 1)
    assert(IO_BANK0_GPIO25_CTRL.funcsel == 5)
    assert(SIO_GPIO_OE as u32 & (1 << 25) != 0)
    assert(!out_bit(25))
    led.toggle()
    assert(out_bit(25))
    led.toggle()
    assert(!out_bit(25))
    led.leak()
}

#[test]
fn set_high_and_low() {
    let o = gpio.pin(GPIO15).output()
    o.set_high()
    assert(out_bit(15))
    o.set(false)
    assert(!out_bit(15))
    o.set(true)
    assert(out_bit(15))
    let p = o.release()
    assert(SIO_GPIO_OE as u32 & (1 << 15) == 0 && !out_bit(15))
}

#[test]
fn input_pulls() {
    let up = gpio.pin(GPIO2).input(pullup)
    assert(PADS_BANK0_GPIO2.pue == 1 && PADS_BANK0_GPIO2.pde == 0 && PADS_BANK0_GPIO2.ie == 1)
    assert(up.is_high() && !up.is_low())
    let down = gpio.pin(GPIO3).input(pulldown)
    assert(PADS_BANK0_GPIO3.pue == 0 && PADS_BANK0_GPIO3.pde == 1)
    assert(down.is_low())
    let free = gpio.pin(GPIO4).input()
    assert(PADS_BANK0_GPIO4.pue == 0 && PADS_BANK0_GPIO4.pde == 0)
    assert(IO_BANK0_GPIO4_CTRL.funcsel == 5 && SIO_GPIO_OE as u32 & (1 << 4) == 0)
    let p = down.close()
    assert(PADS_BANK0_GPIO3.pde == 1)
    up.leak()
    free.leak()
}
