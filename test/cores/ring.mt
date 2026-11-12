// mote: check --cores
// A ring Spsc awaited on core 0 (docs/cores.md §5): frames of four words
// from core 1 (no executor), pushed with .block() every 50 us; core 0's
// async fn main awaits each, asleep in between: its pop says it sleeps
// (rx_wait, under the spinlock) and core 1's push rings it, one word
// through the SIO FIFO, which interrupts core 0 (sync.wake).
use hal.gpio
use sync.Spsc

static q: shared Spsc<[u32; 4], 2> = Spsc.new()

core 1 {
    let sent = gpio.pin(GPIO2).output()
    var n: u32 = 1
    while n <= 20 {
        q.push([n, n, n, n]).block()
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
        let w = await q.pop()
        if w[3] == want {
            got.toggle()
        } else {
            bad.set(true)
        }
        want += 1
    }
}
