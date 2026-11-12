// mote: ir
// On the micro executor a select has at most two arms.
static A: Atomic<bool> = Atomic.new(false)
static B: Atomic<bool> = Atomic.new(false)
static C: Atomic<bool> = Atomic.new(false)

async fn main() {
    // error@+1: a select with 3 arms; the micro executor polls at most ASYNC_MAX_SELECT (2) (the full executor, [std] exec = "full", takes up to EXEC_MAX_SELECT (16))
    select {
        _ = A.wait() => {}
        _ = B.wait() => {}
        _ = C.wait() => {}
    }
}
