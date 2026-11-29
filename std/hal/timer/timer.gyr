// Time: busy-wait delays (docs/avr.md §6.8), and on the micro executor
// timer.after (docs/exec.md §4).
//
// delay: the count is a comptime constant from the device's clock (F_CPU)
// when the duration is a constant at its call: delay(500.ms()) takes
// exactly 500 ms of cycles, rounded up to whole cycles. A duration computed
// at run time waits in passes of ten cycles. Interrupts that run during a
// delay lengthen it.

use exec.event
use hal.timer.tick

pub fn delay(d: Duration) { d.spin() }

// Waits at least d on the micro executor: the task counts ticks of
// hal.timer.tick down from d / TICK + 1 (the first tick may come at once)
// and is polled again after each tick. The count is as wide as it has to
// be: a byte when it fits one (d up to 4.1 s at 1 MHz), two bytes up to
// 65 535 ticks (17.9 min), four up to 2^32 - 1 (2.2 years), else eight,
// which every Duration fits, so no wait is cut short. For a constant d
// only the branch it needs is left (the constant folding); a d computed at
// run time keeps all four. It is no level of its own: it is copied into
// the task that awaits it, whose state keeps the count (docs/exec.md §4,
// docs/passes.md §9.1).
//
// On the full executor (docs/exec.md §14.4) the wait is a deadline in the
// timer queue, n = event.ticks_of(d) ticks of the executor's clock ahead,
// and the task is polled once, when it comes. A deadline lies less than
// 2^31 ticks ahead; a longer wait goes in steps of 2^30 ticks (17.9 min at
// 1 µs), so no Duration is refused or cut short.
pub async fn after(d: Duration) {
    if event.exec_full() {
        tick.wanted()
        let n = event.ticks_of(d)
        if n <= 0x7FFF_FFFF {
            let at = event.now() +% n as u32
            while !event.due(at) {
                if event.prio() { event.queue(at) } else { event.schedule(at) }
                await event.pending()
            }
        } else {
            var left = n
            while left > 0 {
                let step = if left > 0x4000_0000 { 0x4000_0000 } else { left }
                let at = event.now() +% step as u32
                while !event.due(at) {
                    if event.prio() { event.queue(at) } else { event.schedule(at) }
                    await event.pending()
                }
                left -= step
            }
        }
        return
    }
    let n = d / tick.TICK + 1
    tick.wanted()
    if n <= 0xFF {
        var left = n as u8
        loop {
            await event.pending()
            if event.ticked() {
                left -%= 1
                if left == 0 { return }
            }
        }
    } else if n <= 0xFFFF {
        var left = n as u16
        loop {
            await event.pending()
            if event.ticked() {
                left -%= 1
                if left == 0 { return }
            }
        }
    } else if n <= 0xFFFF_FFFF {
        var left = n as u32
        loop {
            await event.pending()
            if event.ticked() {
                left -%= 1
                if left == 0 { return }
            }
        }
    } else {
        var left = n
        loop {
            await event.pending()
            if event.ticked() {
                left -%= 1
                if left == 0 { return }
            }
        }
    }
}
