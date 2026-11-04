// mote: size --target attiny85
// timer.after(18.min()) on the micro executor: 1080 s / 16.384 ms + 1 =
// 65 918 ticks, past the 65 535 a two-byte count holds, so the count is
// four bytes (docs/exec.md §4). minutes.run.sim checks that the wait
// ends at tick 65 918, not at 65 535 (1073.7 s), where a two-byte count
// cut short would end it.
use hal.{gpio, timer}

async fn main() -> never {
    let led = gpio.pin(PB0).output()
    loop {
        await timer.after(18.min())
        led.toggle()
    }
}
