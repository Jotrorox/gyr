// mote: ir --target attiny85 --verify
// hal.power's reset is `intrinsic restart()` and a loop (docs/ir.md §4):
// the backend makes it the watchdog's timed sequence, or behind a
// micronucleus bootloader a jump into __reboot (docs/hw.md §5).
use hal.{gpio, power}

fn main() -> never {
    let led = gpio.pin(PB1).output()
    led.set_high()
    power.reset()
}
