// mote: size
// The USB-visible probe (docs/hw.md §6): the only way this board talks to
// the host without extra hardware is USB itself. The program holds D-
// (PB3) low from its start, which the host sees as the board unplugged;
// runs the heartbeat on the LED for RUN, measured by its own timer tick;
// then resets with power.reset(), which behind micronucleus 1.x is a jump
// into the bootloader (a watchdog reset would leave the part resetting
// every 16 ms, docs/hw.md §5): the bootloader releases D-, disconnects
// for 500 ms and enumerates again as 16d0:0753. test/hw/usb_period.sh
// times each absence against RUN. Nothing the program keeps in RAM
// survives the bootloader, and the probe relies on none of it.
use hal.{gpio, power, timer}

const RUN: Duration = 60.s()

async fn heartbeat() -> never {
    let led = gpio.pin(PB1).output()
    loop {
        led.toggle()
        await timer.after(500.ms())
    }
}

async fn main() -> never {
    let dminus = gpio.pin(PB3).output()
    spawn heartbeat()
    await timer.after(RUN)
    power.reset()
}
