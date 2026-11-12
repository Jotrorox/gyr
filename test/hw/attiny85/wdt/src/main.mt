// mote: size
// What a watchdog reset does behind micronucleus 1.06 (docs/hw.md §5):
// the LED on for a second, then the watchdog in reset mode with its
// shortest timeout, written directly (power.reset() would jump into the
// bootloader instead). micronucleus starts again after the reset, but it
// never clears MCUSR, and while WDRF is set the watchdog cannot be
// stopped: 16 ms later it resets the part again, and again, until the
// board is unplugged. wdt.run.sim shows the loop in the simulator; on the
// board the LED goes off after a second and the board stays off the bus.
use hal.{gpio, timer}
use hal.devices.attiny85.WDTCR

fn main() -> never {
    let led = gpio.pin(PB1).output()
    led.set_high()
    timer.delay(1.s())
    WDTCR = 0x18
    WDTCR = 0x08
    loop {}
}
