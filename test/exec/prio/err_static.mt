// mote: check
// A plain static var that tasks of two executors touch (docs/exec.md
// §15.5): the high one preempts thread mode anywhere, as an ISR does.
static var COUNT: u32 = 0
static SHARED: Atomic<u32> = Atomic.new(0)

fn bump() {
    // error@+1: static var 'COUNT' is touched by tasks of two executors, low (task main) and high (task motor), through bump; a higher executor preempts a lower one anywhere, so what their tasks share must be an Atomic<T>, a Critical<T> or a sync primitive (docs/exec.md §15.5)
    COUNT += 1
    SHARED.add(1)
}

#[executor(priority = high)]
async fn motor() {
    bump()
}

async fn main() {
    spawn motor()
    bump()
}
