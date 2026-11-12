// mote: size --tasks
// Two Spscs on the SIO FIFOs, one each way, each awaited by an executor
// (docs/cores.md §5): core 0 sends 1..20 on `down` (0 to 1), one at a
// time, and awaits each answer on `up` (1 to 0); core 1's main awaits each
// word and answers it times ten. Each word interrupts the core it comes to
// and wakes its executor: core 1 takes SIO_IRQ_PROC1 on the RP2040
// (CORE_VECTORS), the RP2350's one line on its own NVIC. The ends that
// send do not wait (try_push: one word at a time never fills a FIFO), so
// each direction has its one user; an awaited push would ring the other
// way, into the other queue's FIFO (err_fifo_ways.mt). GPIO2 toggles per
// word core 1 takes in order, GPIO1 per answer core 0 takes in order;
// GPIO4 or GPIO3 high on one out of order or a full FIFO.
use hal.{gpio, timer}
use sync.Spsc

static down: shared Spsc<u32, 8> = Spsc.new()
static up: shared Spsc<u32, 8> = Spsc.new()

core 1 {
    async fn main() -> never {
        let led = gpio.pin(GPIO2).output()
        let bad = gpio.pin(GPIO4).output()
        var want: u32 = 1
        loop {
            let w = await down.pop()
            if w == want { led.toggle() } else { bad.set(true) }
            if !up.try_push(w * 10) { bad.set(true) }
            want += 1
        }
    }
}

async fn main() {
    let got = gpio.pin(GPIO1).output()
    let bad = gpio.pin(GPIO3).output()
    var n: u32 = 1
    while n <= 20 {
        if !down.try_push(n) { bad.set(true) }
        let s = await up.pop()
        if s == n * 10 { got.toggle() } else { bad.set(true) }
        n += 1
        await timer.after(30.us())
    }
    got.leak()
    bad.leak()
}
