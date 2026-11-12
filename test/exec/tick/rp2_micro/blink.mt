// mote: size --tasks
// [std] tick = "100us" on the RP2040's micro executor (docs/exec.md §13):
// the tick's alarm every 100 µs (EXEC_TICK_US), so a wait of 250 us is
// 250 / 100 + 1 = 3 ticks, not 1 tick of the default 1 ms.
use hal.{gpio, timer}

async fn main() {
    var led = gpio.pin(GPIO25).output()
    loop {
        led.toggle()
        await timer.after(250.us())
    }
}
