// mote: size
// test/exec/long/minutes on the RP2040 (docs/exec.md §4, §13): a wait
// longer than a two-byte count of ticks. The RP2040's tick is 1 ms, so
// 70 s is 70 001 ticks, beyond 65 535: the task's count is four bytes
// (mote size --tasks), and the wait is not cut short.
use hal.{gpio, timer}

async fn main() -> never {
    let led = gpio.pin(GPIO25).output()
    loop {
        await timer.after(70.s())
        led.toggle()
    }
}
