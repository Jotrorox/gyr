// mote: size --tasks
// core 1 runs an executor of its own: its async fn main blinks GPIO2
// every 100 us while core 0's blinks GPIO1 every 150 us.
use hal.{gpio, timer}

core 1 {
    async fn main() -> never {
        let led = gpio.pin(GPIO2).output()
        loop {
            led.toggle()
            await timer.after(100.us())
        }
    }
}

async fn main() -> never {
    let led = gpio.pin(GPIO1).output()
    loop {
        led.toggle()
        await timer.after(150.us())
    }
}
