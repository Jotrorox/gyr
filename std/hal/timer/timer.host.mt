// Time on a host (docs/exec.md §16): timer.mt's names. On the executor
// (async fn main) timer.after is a deadline in the full executor's timer
// queue, as on a part; where no executor runs (`.block()` in a plain fn
// main, a test) there is no tick to count, so the thread sleeps for d on
// the spot (os.clock.sleep), as a descriptor's wait blocks there
// (docs/os.md §3.1). delay sleeps too: a host has no cycle count to spin.

use exec.event
use hal.timer.tick
use os.clock

pub fn delay(d: Duration) { clock.sleep(d) }

pub async fn after(d: Duration) {
    if event.exec_full() {
        tick.wanted()
        let n = event.ticks_of(d)
        if n <= 0x7FFF_FFFF {
            let at = event.now() +% n as u32
            while !event.due(at) {
                event.schedule(at)
                await event.pending()
            }
        } else {
            var left = n
            while left > 0 {
                let step = if left > 0x4000_0000 { 0x4000_0000 } else { left }
                let at = event.now() +% step as u32
                while !event.due(at) {
                    event.schedule(at)
                    await event.pending()
                }
                left -= step
            }
        }
        return
    }
    clock.sleep(d)
}
