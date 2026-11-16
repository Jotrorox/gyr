// mote: check
// The atomics' self-test (docs/hw.md §15, docs/ir.md §2.4): main updates
// Atomics in a loop while a task at the high priority level, woken every
// 50 µs by the TIMER's alarm, updates the same ones from its interrupt
// level, preempting main between any two instructions. On the RP2350 an
// Atomic's add, or and swap are ldrex/strex loops (an exception between
// the two clears the monitor and the strex fails, so the loop retries);
// on the RP2040 they mask interrupts.
//
//   1. the high task ran its 500 rounds while main looped (within 2 s);
//   2. no add was lost: the count is main's adds plus the task's;
//   3. or: each side set its own bits of a word, all of them are set;
//   4. swap: each value main put in a slot by swap came out once, by the
//      task's swap or main's last one: the sums agree;
//   5. the reboot into BOOTSEL 3 s after the start.
use selftest
use hal.timer

static COUNT: Atomic<u32> = Atomic.new(0)
static BITS: Atomic<u32> = Atomic.new(0)
static SLOT: Atomic<u32> = Atomic.new(0)
static TAKEN: Atomic<u32> = Atomic.new(0)
static ROUNDS: Atomic<u32> = Atomic.new(0)

#[executor(priority = high)]
async fn other() {
    var k: u32 = 0
    while k < 500 {
        COUNT.add(3)
        BITS.or(1 << (16 + k % 16))
        let v = SLOT.swap(0)
        TAKEN.add(v)
        ROUNDS.add(1)
        k += 1
        await timer.after(50.us())
    }
}

async fn main() {
    let c = selftest.start()
    spawn other()
    var adds: u32 = 0
    var put: u32 = 0
    var mine: u32 = 0
    while ROUNDS.load() < 500 && selftest.us(&c) < 2_000_000 {
        COUNT.add(1)
        adds += 1
        BITS.or(1 << (adds % 16))
        let v = adds % 1000 + 1
        mine += SLOT.swap(v)
        put += v
    }
    await selftest.check(ROUNDS.load() == 500, 1)
    await selftest.check(COUNT.load() == adds + 3 * 500, 2)
    await selftest.check(BITS.load() == 0xFFFF_FFFF, 3)
    mine += SLOT.swap(0)
    await selftest.check(mine + TAKEN.load() == put, 4)
    await selftest.pass(&c, 3.s())
}
