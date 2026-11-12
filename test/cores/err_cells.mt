// mote: check
// Between cores only a shared Spsc (docs/cores.md §3): an Atomic two
// programs reach is refused (it serves an ISR and its program on one
// core), and so is a Spsc two programs reach that is not declared shared.
use sync.Spsc

static READY: Atomic<bool> = Atomic.new(false)
static q: Spsc<u32, 4> = Spsc.new()

core 1 {
    loop {
        // error@+1: 'READY' (Atomic<bool>) is reached by two programs, core 0 (main) and core 1 (core.1); Atomic and Critical serve an ISR and its program on one core, the executor's sync primitives the tasks of one program: between cores use a shared sync.Spsc (docs/cores.md §3)
        READY.store(true)
        // error@+1: 'q' is reached by two programs, core 0 (main) and core 1 (core.1); a static two cores share is declared shared: static q: shared Spsc<u32, 4> (docs/cores.md §3)
        _ = q.try_pop()
    }
}

fn main() -> never {
    loop {
        if READY.load() {
            _ = q.try_push(7)
        }
    }
}
