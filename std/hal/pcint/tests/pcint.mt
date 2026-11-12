// hal.pcint on the RP2040 under mote test (docs/exec.md §13): enable
// turns on the pin's bits in PROC0_INTEn for the sense asked (level low,
// edge low, edge high: 1, 4, 8 at the pin's nibble) and IO_IRQ_BANK0 at
// the NVIC; disable turns the pin's four off and leaves the others.
use hal.{gpio, pcint}

// The program's own handler of the bank (pcint.enable turns it on).
#[isr(IO_IRQ_BANK0)]
fn bank() {}

#[test]
fn enable_and_disable() {
    let a = gpio.pin(GPIO2).input(pullup)
    let b = gpio.pin(GPIO3).input(pullup)
    let c = gpio.pin(GPIO9).input(pullup)
    pcint.enable(a, edge = falling)
    pcint.enable(b)
    pcint.enable(c, edge = rising)
    assert(IO_BANK0_PROC0_INTE0 as u32 == 0x4 << 8 | 0xC << 12)
    assert(IO_BANK0_PROC0_INTE1 as u32 == 0x8 << 4)
    pcint.disable(a)
    assert(IO_BANK0_PROC0_INTE0 as u32 == 0xC << 12)
    a.leak()
    b.leak()
    c.leak()
}

#[test]
fn low_level() {
    let d = gpio.pin(GPIO16).input(pullup)
    pcint.enable(d, edge = low)
    assert(IO_BANK0_PROC0_INTE2 as u32 == 1)
    d.leak()
}
