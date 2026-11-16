// mote: check
// The two cores' self-test (docs/hw.md §15, docs/cores.md): core 1
// launched through its core block, with an executor of its own, and words
// both ways on the SIO FIFOs, each awaited asleep and woken by the FIFO's
// interrupt; then frames from core 1 to core 0 on a ring Spsc in shared
// SRAM, polled at both ends (an awaited end would need the FIFOs too).
//
//   1. core 1 answers each of 100 words w on `down` with w * w + 3 on
//      `up`, in order;
//   2. core 1 counted every word it took in order (its count, sent back);
//   3. 50 frames [n, n * 7 + 1] core 1 pushes on the ring arrive whole
//      and in order;
//   4. the reboot into BOOTSEL 5 s after the start.
use selftest
use hal.timer
use sync.Spsc

static down: shared Spsc<u32, 8> = Spsc.new()
static up: shared Spsc<u32, 8> = Spsc.new()
static frames: shared Spsc<[u32; 2], 4> = Spsc.new()

core 1 {
    async fn main() -> never {
        var want: u32 = 1
        var good: u32 = 0
        loop {
            let w = await down.pop()
            if w == want {
                good += 1
            }
            want += 1
            if w == 0 {
                let _ = up.try_push(good)
                var k: u32 = 1
                while k <= 50 {
                    while !frames.try_push([k, k * 7 + 1]) {
                        await timer.after(50.us())
                    }
                    k += 1
                }
            } else {
                let _ = up.try_push(w * w + 3)
            }
        }
    }
}

async fn main() {
    let c = selftest.start()
    var n: u32 = 1
    while n <= 100 {
        await selftest.check(down.try_push(n), 1)
        let s = await up.pop()
        await selftest.check(s == n * n + 3, 1)
        n += 1
        await timer.after(20.us())
    }
    await selftest.check(down.try_push(0), 2)
    await selftest.check(await up.pop() == 100, 2)
    var k: u32 = 1
    var tries: u32 = 0
    while k <= 50 && tries < 10_000 {
        match frames.try_pop() {
            Some(f) => {
                await selftest.check(f[0] == k && f[1] == k * 7 + 1, 3)
                k += 1
            }
            None => await timer.after(30.us()),
        }
        tries += 1
    }
    await selftest.check(k == 51, 3)
    await selftest.pass(&c, 5.s())
}
