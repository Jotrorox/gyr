// mote: stack
// The worst nesting of three executor levels and a device interrupt
// (docs/stack.md §10.3), made by the program itself so that each level is
// at its deepest point when the next one comes: the task of thread mode,
// in low_deep, signals the mid task, whose executor (SPARE_IRQ_0, priority
// 0x80) preempts it at once; the mid task, in mid_deep, signals the high
// one (PendSV, 0x40), which preempts it; the high task, in high_deep,
// pends TIMER_IRQ_3, a device interrupt at 0, which preempts it. mote
// stack adds the deepest entry of each priority to main's; nest.run.sim
// runs it and the simulator's watermark lies within 8 bytes below that
// (test/exec/prio/run.sh checks it on both parts).
use exec.full.{Signal}
use hal.timer

static MID: Signal<u32> = Signal.new()
static HIGH: Signal<u32> = Signal.new()
static TOPS: Atomic<u32> = Atomic.new(0)
static SUM: Atomic<u32> = Atomic.new(0)

#[isr(TIMER_IRQ_3)]
fn top() {
    var a: [u32; 4] = [TOPS.load(); 4]
    a[TOPS.load() as usize & 3] = 7
    TOPS.store(a[0] +% a[1] +% 1)
}

fn low_deep(n: u32) -> u32 {
    var a: [u32; 16] = [n; 16]
    MID.signal(n)
    a[n as usize & 15] +% 1
}

fn mid_deep(n: u32) -> u32 {
    var a: [u32; 12] = [n; 12]
    HIGH.signal(n)
    a[n as usize % 12] +% 1
}

fn high_deep(n: u32) -> u32 {
    var a: [u32; 8] = [n; 8]
    NVIC_ISPR.timer_irq_3 = 1
    a[n as usize & 7] +% 1
}

#[executor(priority = mid)]
async fn middle() -> never {
    loop {
        let n = await MID.wait()
        SUM.add(mid_deep(n))
    }
}

#[executor(priority = high)]
async fn upper() -> never {
    loop {
        let n = await HIGH.wait()
        SUM.add(high_deep(n))
    }
}

async fn lower() -> never {
    var n: u32 = 0
    loop {
        SUM.add(low_deep(n))
        n += 1
        if n == 3 {
            loop {}
        }
    }
}

async fn main() {
    NVIC_ISER.timer_irq_3 = 1
    await timer.after(10.us())   // a timer wait: under opt = "debug" the clock's set-up stays linked
    spawn upper()
    spawn middle()
    spawn lower()
}
