// mote: check
// The priority executors' self-test (docs/hw.md §15, docs/exec.md §15): a
// task at #[executor(priority = high)] runs on its alarm while main, a
// task of thread mode, spins and never awaits.
//
//   1. the high task's twenty waits of 1 ms all end while main spins
//      (within 2 s);
//   2. each one ends at most 100 µs after its deadline: it preempts the
//      spinning task, which an equal task could not (test/exec/prio's
//      spin.mt);
//   3. main's spin went on meanwhile;
//   4. the reboot into BOOTSEL 4 s after the start.
use selftest
use hal.timer

static DONE: Atomic<u32> = Atomic.new(0)
static WORST: Atomic<u32> = Atomic.new(0)
static SPINS: Atomic<u32> = Atomic.new(0)

#[executor(priority = high)]
async fn ticker() {
    var k: u32 = 0
    while k < 20 {
        let due = exec_now() +% 1000
        await timer.after(1.ms())
        let late = exec_now() -% due
        if late > WORST.load() {
            WORST.store(late)
        }
        DONE.add(1)
        k += 1
    }
}

async fn main() {
    let c = selftest.start()
    spawn ticker()
    while DONE.load() < 20 && selftest.us(&c) < 2_000_000 {
        SPINS.add(1)
    }
    await selftest.check(DONE.load() == 20, 1)
    await selftest.check(WORST.load() <= 100, 2)
    await selftest.check(SPINS.load() > 1000, 3)
    await selftest.pass(&c, 4.s())
}
