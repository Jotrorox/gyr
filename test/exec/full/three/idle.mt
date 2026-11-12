// mote: size
// The idle test (docs/exec.md §14.10): a task that toggles GPIO25 once a
// second, and nothing else. Between deadlines the timer queue arms
// TIMER's alarm for the next one and the core sleeps in WFI; idle.run.sim
// runs it ten seconds, and test/exec/full/run.sh checks that the core was
// asleep for more than 99 % of them.
use hal.{gpio, timer}

async fn main() {
    var led = gpio.pin(GPIO25).output()
    loop {
        led.toggle()
        await timer.after(1.s())
    }
}
