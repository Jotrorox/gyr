// mote: check
// What a shared static may be (docs/cores.md §3, §4): a sync type made
// for two cores (sync.Spsc); the full executor's sync primitives serve the
// tasks of one program; Atomic and Critical an ISR and its program; a
// shared static is not var; `in` names a region every core reaches.
use exec.full.Channel
use sync.Spsc

// error@+1: 'flag' is declared shared, and Atomic<bool> is no sync type made for two cores: a shared static is a sync.Spsc, a sync.Channel or a sync.Watch (docs/cores.md §3)
static flag: shared Atomic<bool> = Atomic.new(false)
// error@+1: 'ch' is declared shared, and Channel<u8, 4> is the full executor's, for the tasks of one program: between cores use sync.Spsc, sync.Channel or sync.Watch (docs/cores.md §4)
static ch: shared Channel<u8, 4> = Channel.new()
// error@+1: shared static 'q' is not var: its type's functions change it
static shared var q: Spsc<u32, 4> = Spsc.new()
// error@+1: 'r' is in flash, which is no region of the rp2040's MEMORY
static r: shared Spsc<u32, 4> in flash = Spsc.new()
// error@+1: shared static 'x' is in xip, which the rp2040's cores do not all reach (SHARED in its manifest names the regions they do)
static x: shared Spsc<u32, 4> in xip = Spsc.new()
static s: shared Spsc<u32, 4> in sram = Spsc.new()

core 1 {
    loop {
        _ = s.try_pop()
    }
}

fn main() -> never {
    loop {
        _ = s.try_push(1)
    }
}
