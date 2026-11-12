// The full executor (doc.pdf, "Concurrency": Tier 1+; docs/exec.md §14):
// a ready mask sized from the program's wakers, one waker per task, a
// timer queue of deadlines sorted as they come, and WFI (sleep on AVR)
// when nothing is ready. async fn main runs on it when mote.toml says
// `[std] exec = "full"`, or the part's CAPS has datastacks and nothing
// says "micro"; the compiler then loads this module and starts run() at
// reset (docs/exec.md §14.1).
//
// Its state is exec.event's: the ready mask and the timer queue, which
// the compiler sizes, the waker being polled, the alarm's flag. What it
// needs of the part is exec.event's clock (clock.mt, clock.arm.mt).
// The sync primitives (Signal, Channel, Mutex, PubSub, Watch) are the
// module's other files; join and with_timeout are below.

use exec.event
use hal.cpu
use hal.timer

// Built-ins that async lowering replaces (docs/exec.md §2, §14.2): the
// number of wakers, and the poll of waker w (its task slot's poll, or
// every live instance of its dynamic pool).
#[intrinsic] fn slots() -> u8
#[intrinsic] fn poll(slot: u8) -> bool

// with_timeout's error (docs/exec.md §14.8).
pub enum Timeout { Elapsed }

pub fn run() -> never {
    clock_start()
    event.wake_bits(0xFFFF_FFFF)   // the first round polls every slot: main starts
    loop {
        timer_queue()   // start.mt, start.arm.mt: none of it without a clock
        // With interrupts masked: a waker set or an alarm raised after
        // this test leaves its interrupt pending, which ends the WFI at
        // once (docs/thumb.md §6.5; on AVR `sei ; sleep`): no wake-up is
        // lost between the test and the sleep.
        cpu.cli()
        let m = event.take_ready()
        if m == 0 {
            idle()
        } else {
            cpu.sei()
            if slots() > 0 { if m & 0x1 != 0 { event.set_current(0); poll(0) } }
            if slots() > 1 { if m & 0x2 != 0 { event.set_current(1); poll(1) } }
            if slots() > 2 { if m & 0x4 != 0 { event.set_current(2); poll(2) } }
            if slots() > 3 { if m & 0x8 != 0 { event.set_current(3); poll(3) } }
            if slots() > 4 { if m & 0x10 != 0 { event.set_current(4); poll(4) } }
            if slots() > 5 { if m & 0x20 != 0 { event.set_current(5); poll(5) } }
            if slots() > 6 { if m & 0x40 != 0 { event.set_current(6); poll(6) } }
            if slots() > 7 { if m & 0x80 != 0 { event.set_current(7); poll(7) } }
            if slots() > 8 { if m & 0x100 != 0 { event.set_current(8); poll(8) } }
            if slots() > 9 { if m & 0x200 != 0 { event.set_current(9); poll(9) } }
            if slots() > 10 { if m & 0x400 != 0 { event.set_current(10); poll(10) } }
            if slots() > 11 { if m & 0x800 != 0 { event.set_current(11); poll(11) } }
            if slots() > 12 { if m & 0x1000 != 0 { event.set_current(12); poll(12) } }
            if slots() > 13 { if m & 0x2000 != 0 { event.set_current(13); poll(13) } }
            if slots() > 14 { if m & 0x4000 != 0 { event.set_current(14); poll(14) } }
            if slots() > 15 { if m & 0x8000 != 0 { event.set_current(15); poll(15) } }
            if slots() > 16 { if m & 0x10000 != 0 { event.set_current(16); poll(16) } }
            if slots() > 17 { if m & 0x20000 != 0 { event.set_current(17); poll(17) } }
            if slots() > 18 { if m & 0x40000 != 0 { event.set_current(18); poll(18) } }
            if slots() > 19 { if m & 0x80000 != 0 { event.set_current(19); poll(19) } }
            if slots() > 20 { if m & 0x100000 != 0 { event.set_current(20); poll(20) } }
            if slots() > 21 { if m & 0x200000 != 0 { event.set_current(21); poll(21) } }
            if slots() > 22 { if m & 0x400000 != 0 { event.set_current(22); poll(22) } }
            if slots() > 23 { if m & 0x800000 != 0 { event.set_current(23); poll(23) } }
            if slots() > 24 { if m & 0x1000000 != 0 { event.set_current(24); poll(24) } }
            if slots() > 25 { if m & 0x2000000 != 0 { event.set_current(25); poll(25) } }
            if slots() > 26 { if m & 0x4000000 != 0 { event.set_current(26); poll(26) } }
            if slots() > 27 { if m & 0x8000000 != 0 { event.set_current(27); poll(27) } }
            if slots() > 28 { if m & 0x10000000 != 0 { event.set_current(28); poll(28) } }
            if slots() > 29 { if m & 0x20000000 != 0 { event.set_current(29); poll(29) } }
            if slots() > 30 { if m & 0x40000000 != 0 { event.set_current(30); poll(30) } }
            if slots() > 31 { if m & 0x80000000 != 0 { event.set_current(31); poll(31) } }
        }
    }
}

// with_timeout(d, fut): fut's result, Ok(v), or Err(Timeout.Elapsed) when
// d passes first, and the future that loses is cancelled with its glue
// (docs/exec.md §14.8). join(a, b, …): waits for every future, which all
// run meanwhile, and gives their results as a tuple. A future cannot be a
// parameter's type, so the compiler types both and lowers them where they
// are awaited (`await with_timeout(2.s(), btn.edge())`): with_timeout is
// a select of fut and timeout_wait(d), join one await point on all of its
// futures; neither is an extra task.
#[intrinsic] pub async fn with_timeout(d: Duration) -> Result<(), Timeout>
#[intrinsic] pub async fn join()

// with_timeout's clock.
pub async fn timeout_wait(d: Duration) { await timer.after(d) }
