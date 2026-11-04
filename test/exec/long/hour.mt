// mote: size --tasks --target attiny85
// doc.pdf writes `timer.after(1.h())`. One hour is 3600 s / 16.384 ms + 1
// = 219 727 ticks, more than two bytes count (65 535 ticks, 17.9 min):
// the count is four bytes, chosen at compile time because the duration
// is a constant (docs/exec.md §4), and the wait is not cut short. The
// shorter waits of test/exec/accept.mt keep their one-byte counts.
// minutes.mt runs a wait past the two-byte limit.
use hal.{gpio, timer}

async fn main() -> never {
    let led = gpio.pin(PB0).output()
    loop {
        await timer.after(1.h())
        led.toggle()
    }
}
