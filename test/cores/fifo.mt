// mote: size --tasks
// A Spsc on the SIO FIFO, awaited (docs/cores.md §4, §5): its element is
// a u32 and N is 8, so each value is one word through the FIFO from core 1
// to core 0. Core 1 (no executor) pushes 1, 2, …, 20 with .block(), one
// every 50 us; core 0's async fn main awaits each on the full executor,
// asleep in WFI in between, woken by the FIFO's interrupt (SIO_IRQ_PROC0,
// sync.wake), and toggles GPIO1 for each word that comes in order, GPIO3
// high for one that does not. GPIO2 is core 1's, toggled per push.
use hal.gpio
use sync.Spsc

static words: shared Spsc<u32, 8> = Spsc.new()

core 1 {
    let sent = gpio.pin(GPIO2).output()
    var n: u32 = 1
    while n <= 20 {
        words.push(n).block()
        sent.toggle()
        n += 1
        50.us().spin()
    }
    loop {}
}

async fn main() -> never {
    let got = gpio.pin(GPIO1).output()
    let bad = gpio.pin(GPIO3).output()
    var want: u32 = 1
    loop {
        let w = await words.pop()
        if w == want {
            got.toggle()
        } else {
            bad.set(true)
        }
        want += 1
    }
}
