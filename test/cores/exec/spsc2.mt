// mote: check --cores
// Spsc's awaited ends in both directions, an executor on each core
// (docs/cores.md §5): core 0 pushes 20 frames into the ring `down`,
// awaiting room, every 40 us; core 1's executor awaits each, checks it,
// toggles GPIO2 and answers its sequence number on the FIFO-form `up`,
// which core 0's second task awaits, toggling GPIO1 per answer in order
// (GPIO3 high on anything out of order). Both cores sleep in between.
use hal.{gpio, timer}
use sync.Spsc

struct Frame {
    seq: u32,
    data: [u32; 4],
}

static down: shared Spsc<Frame, 2> = Spsc.new()
static up: shared Spsc<u32, 9> = Spsc.new()

core 1 {
    async fn main() -> never {
        let led = gpio.pin(GPIO2).output()
        let bad = gpio.pin(GPIO4).output()
        var want: u32 = 1
        loop {
            let f = await down.pop()
            if f.seq != want || f.data[3] != f.seq * 4 {
                bad.set(true)
            }
            led.toggle()
            await up.push(f.seq)
            want += 1
        }
    }
}

async fn answers(got: gpio.Output, bad: gpio.Output) -> never {
    var o = got
    var b = bad
    var want: u32 = 1
    loop {
        let s = await up.pop()
        if s == want {
            o.toggle()
        } else {
            b.set(true)
        }
        want += 1
    }
}

async fn main() {
    spawn answers(gpio.pin(GPIO1).output(), gpio.pin(GPIO3).output())
    var n: u32 = 1
    while n <= 20 {
        await down.push(Frame { seq: n, data: [n, n * 2, n * 3, n * 4] })
        n += 1
        await timer.after(40.us())
    }
}
