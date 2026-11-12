// mote: size --tasks
// [std] tick = "16384us" on the ATmega328P at 16 MHz (docs/exec.md §14.4):
// Timer0's prescaler 1024 (TCCR0B = 5), one overflow a tick, 16 times
// fewer interrupts than the default 1.024 ms. A wait of 100 ms is 100 /
// 16.384 + 1 = 7 ticks, 114.7 ms: PB5 toggles at that period.
use hal.{gpio, timer}

async fn main() {
    var led = gpio.pin(PB5).output()
    loop {
        led.toggle()
        await timer.after(100.ms())
    }
}
