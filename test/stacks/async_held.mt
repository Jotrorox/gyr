// mote: size --stacks
// A growing array held across an await keeps its data stack while other
// tasks run (docs/stacks.md §3.4): 'samples' in the task 'collect' is
// live at each await, so it gets a stack no other function's arrays use;
// 'tmp' in 'report' lives within one poll and shares main's stack.
use hal.timer

static var done: Atomic<bool> = Atomic.new(false)
static var total: Atomic<u16> = Atomic.new(0)

fn report(n: u16) -> u16 {
    var tmp: [u16; >..] = []
    for i in 0..3 { tmp.push(n + i) }
    tmp[2]
}

async fn collect() {
    var samples: [u16; >..] = [] max = 8
    for i in 0..8 {
        samples.push(i * 10)
        await timer.after(1.ms())
    }
    var s: u16 = 0
    for v in samples { s += v }
    total.store(s + report(1))
    done.store(true)
}

async fn main() {
    spawn collect()
    while !done.load() { await timer.after(1.ms()) }
    assert(total.load() == 283)
}
