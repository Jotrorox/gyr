// mote: size --tasks
// The shape of a low-power core beside a main one (docs/cores.md §2):
// core 1's block on the micro executor ([core.1] exec = "micro") takes a
// sample every tick of its 1 ms clock and pushes it into the shared ring;
// core 0, on the full executor, awaits each, checks its order (GPIO3 high
// on anything else) and hands it through a Signal to a second task, which
// toggles GPIO1. Each program has its executor's tasks: core 0's wakers,
// core 1's slots.
use exec.full.Signal
use hal.{gpio, timer}
use sync.Spsc

static samples: shared Spsc<u32, 4> = Spsc.new()
static GOT: Signal<u32> = Signal.new()

core 1 {
    async fn main() -> never {
        let led = gpio.pin(GPIO2).output()
        var n: u32 = 1
        loop {
            await timer.after(1.ms())
            await samples.push(n)
            led.toggle()
            n += 1
        }
    }
}

async fn show(out: gpio.Output) -> never {
    var o = out
    loop {
        _ = await GOT.wait()
        o.toggle()
    }
}

async fn main() -> never {
    spawn show(gpio.pin(GPIO1).output())
    let bad = gpio.pin(GPIO3).output()
    var want: u32 = 1
    loop {
        let s = await samples.pop()
        if s != want {
            bad.set(true)
        }
        want += 1
        GOT.signal(s)
    }
}
