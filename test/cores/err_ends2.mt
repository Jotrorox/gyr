// mote: check
// A Channel shared by cores has one receiving program, a Watch one writing
// program (docs/cores.md §4a).
use sync.{Channel, Watch}

// error@+1: 'c' has two receivers, core 0 (main) and core 1 (core.1); a Channel shared by cores has any number of sending programs and one receiving program (docs/cores.md §4a)
static c: shared Channel<u32, 4> = Channel.new()
// error@+1: 'w' has two writers, core 0 (main) and core 1 (core.1); a Watch shared by cores has one writing program and any number of reading programs (docs/cores.md §4a)
static w: shared Watch<u32> = Watch.new()

core 1 {
    _ = c.try_recv()
    w.set(1)
}

fn main() -> never {
    _ = c.try_recv()
    w.set(2)
    loop {}
}
