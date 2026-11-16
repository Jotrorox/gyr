// mote: build -o /dev/null
// A wait of exec.full's Signal in the program on the micro executor:
// nothing there would wake it (the micro executor polls on its own
// events, docs/exec.md §3.1).
use exec.full.Signal
use hal.{gpio, timer}

static KICK: Signal<u32> = Signal.new()

core 1 {
    async fn main() -> never {
        let led = gpio.pin(GPIO2).output()
        loop {
            // error@+1: exec.full's wait waits on a waker of the full executor, and core 1's program runs the micro executor: [core.N] exec = "full" in mote.toml or --exec N=full (docs/exec.md §14.7)
            _ = await KICK.wait()
            led.toggle()
        }
    }
}

async fn main() -> never {
    loop {
        await timer.after(1.ms())
    }
}
