// mote: size --target esp32c6
// An LP pin on the LP timer (docs/cores.md §11): the LP core's micro
// executor toggles LP_GPIO3 (GPIO3) every 5 ms, its tick the LP timer's
// target 1 at 136 counts a millisecond; the HP core starts it and sleeps
// in its executor. blink.run.sim shows the pin in the VCD.
use hal.{lp, timer}

core lp {
    async fn main() -> never {
        let led = lp.output(GPIO3)
        loop {
            led.toggle()
            await timer.after(5.ms())
        }
    }
}

async fn main() -> never {
    core.lp.start()
    loop {
        await timer.after(1.s())
    }
}
