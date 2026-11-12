// mote: check
// A priority executor is a context of its own for the data stacks
// (docs/stacks.md §3.3, docs/exec.md §15.5): a function that declares a
// growing array cannot run both in thread mode's tasks and in the high
// executor's, which preempts them in the middle of a push.
static SEEN: Atomic<u32> = Atomic.new(0)

// error@+1: 'count' declares the growing array 'xs' and runs both in main and in the high executor's tasks: arrays of two contexts never share a stack (docs/stacks.md §3.3)
fn count() -> u32 {
    var xs: [u32; >..] = [1, 2]
    xs.len() as u32
}

#[executor(priority = high)]
async fn motor() {
    SEEN.add(count())
}

async fn main() {
    spawn motor()
    SEEN.add(count())
}
