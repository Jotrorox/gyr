// mote: check
// A Spsc has one producing program and one consuming program (docs/
// cores.md §4): two programs that push one are refused, naming both.
use sync.Spsc

struct Pair {
    a: u32,
    b: u32,
}

// error@+1: 'pairs' has two producers, core 0 (main) and core 1 (core.1); a Spsc has one producing program and one consuming program (docs/cores.md §4)
static pairs: shared Spsc<Pair, 4> = Spsc.new()

core 1 {
    loop {
        _ = pairs.try_push(Pair { a: 1, b: 2 })
    }
}

fn main() -> never {
    loop {
        _ = pairs.try_push(Pair { a: 3, b: 4 })
        _ = pairs.try_pop()
    }
}
