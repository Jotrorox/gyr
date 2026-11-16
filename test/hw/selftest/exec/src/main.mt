// mote: check
// The full executor's self-test (docs/hw.md §15, docs/exec.md §14): tasks,
// a Channel, with_timeout and join, the core asleep in WFI between the
// TIMER's alarms.
//
//   1. two producers share a Channel of four: one awaits room with send,
//      the other retries try_send; main takes all 80 values, slowly at
//      times so the channel fills, and each producer's come in its order;
//   2. their sum is 820 + 40 000 + 820;
//   3. with_timeout(20 ms) on the empty channel times out;
//   4. ... after 20 000 µs, at most 200 µs more;
//   5. with_timeout(50 ms) of a 10 ms wait does not;
//   6. join of a 5 ms and an 8 ms wait ends after 8 ms, not 13;
//   7. the reboot into BOOTSEL 3 s after the start.
use selftest
use exec.full.{Channel, join, with_timeout}
use hal.timer

static CH: Channel<u32, 4> = Channel.new()

async fn sender() {
    var k: u32 = 1
    while k <= 40 {
        await CH.send(k)
        k += 1
        await timer.after(300.us())
    }
}

async fn retrier() {
    var k: u32 = 1001
    while k <= 1040 {
        while !CH.try_send(k) {
            await timer.after(100.us())
        }
        k += 1
        await timer.after(500.us())
    }
}

async fn main() {
    let c = selftest.start()
    spawn sender()
    spawn retrier()
    var a: u32 = 0
    var b: u32 = 1000
    var count: u32 = 0
    var sum: u32 = 0
    while count < 80 {
        let v = await CH.recv()
        if v > 1000 {
            await selftest.check(v == b + 1, 1)
            b = v
        } else {
            await selftest.check(v == a + 1, 1)
            a = v
        }
        count += 1
        sum += v
        if count % 8 == 0 {
            await timer.after(3.ms())
        }
    }
    await selftest.check(sum == 820 + 40_000 + 820, 2)
    var t = selftest.us(&c)
    let r = await with_timeout(20.ms(), CH.recv())
    let w = selftest.us(&c) - t
    await selftest.check(r.is_err(), 3)
    await selftest.check(w >= 20_000 && w <= 20_200, 4)
    let ok = await with_timeout(50.ms(), timer.after(10.ms()))
    await selftest.check(ok.is_ok(), 5)
    t = selftest.us(&c)
    let _ = await join(timer.after(5.ms()), timer.after(8.ms()))
    let j = selftest.us(&c) - t
    await selftest.check(j >= 8_000 && j <= 8_200, 6)
    await selftest.pass(&c, 3.s())
}
