// mote: check --cores
// A Channel shared by two cores, MPSC (docs/cores.md §4a): core 0's task
// and core 1's main each send 50 numbered items (core 0's 1..50, core 1's
// 1001..1050), awaiting room; core 0's main receives all 100. Nothing is
// lost or written twice: each sender's items arrive in its own order, and
// the count and the sum come out right (GPIO1 high when all came, GPIO3
// high on anything wrong); core 1 toggles GPIO2 per send. The speeds come
// from pins, high when slow (test/cores/exec/run.sh runs every pair and a
// slow receiver): GPIO10 core 1's sender (40 us a send, else 3 us),
// GPIO11 core 0's sender (40 us, else 2 us), GPIO12 the receiver (20 us an
// item, else none).
use hal.{gpio, timer}
use sync.Channel

static items: shared Channel<u32, 4> = Channel.new()

core 1 {
    async fn main() -> never {
        let led = gpio.pin(GPIO2).output()
        let slow = gpio.pin(GPIO10).input()
        let pace: u64 = if slow.is_high() { 40 } else { 3 }
        var n: u32 = 1001
        while n <= 1050 {
            await items.send(n)
            led.toggle()
            n += 1
            await timer.after(pace.us())
        }
        loop {
            await timer.after(1000.us())
        }
    }
}

async fn produce(pace: u64) -> never {
    var n: u32 = 1
    while n <= 50 {
        await items.send(n)
        n += 1
        await timer.after(pace.us())
    }
    loop {
        await timer.after(1000.us())
    }
}

async fn main() {
    let done = gpio.pin(GPIO1).output()
    let bad = gpio.pin(GPIO3).output()
    let slow0 = gpio.pin(GPIO11).input()
    let slowr = gpio.pin(GPIO12).input()
    spawn produce(if slow0.is_high() { 40 } else { 2 })
    let lag: u64 = if slowr.is_high() { 20 } else { 0 }
    var a: u32 = 0
    var b: u32 = 1000
    var count: u32 = 0
    var sum: u32 = 0
    while count < 100 {
        let v = await items.recv()
        if v > 1000 {
            if v != b + 1 { bad.set(true) }
            b = v
        } else {
            if v != a + 1 { bad.set(true) }
            a = v
        }
        count += 1
        sum += v
        if lag != 0 { lag.us().spin() }
    }
    if sum == 1275 + 51275 { done.set(true) } else { bad.set(true) }
    done.leak()
    bad.leak()
    slow0.leak()
    slowr.leak()
}
