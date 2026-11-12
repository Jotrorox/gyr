// mote: check
// A Spsc on the SIO FIFO (an integer element of at most 4 bytes, N at
// most 8) carries words from one core to the other, so its two ends are on
// two cores (docs/cores.md §4); and the FIFO from one core to the other
// has one such user (docs/cores.md §5).
use sync.Spsc

// error@+1: 'words' runs on the SIO FIFO (elements of at most 4 bytes, N at most 8), which carries words from one core to the other, and core 0 both pushes and pops it: its two ends are on two cores (docs/cores.md §4)
static words: shared Spsc<u32, 8> = Spsc.new()
static up: shared Spsc<u16, 4> = Spsc.new()
// error@+1: 'up' and 'up2' both need the SIO FIFO from core 1 to core 0: a Spsc of elements of at most 4 bytes (N at most 8) runs on it, and an awaited end of a ring Spsc, a Channel or a Watch rings the other core through it; the FIFO has one such user per direction (docs/cores.md §5)
static up2: shared Spsc<u8, 2> = Spsc.new()
static down: shared Spsc<u32, 16> = Spsc.new()   // N > 8: a ring

core 1 {
    loop {
        _ = up.try_push(3)
        _ = up2.try_push(4)
        _ = down.try_pop()
    }
}

fn main() -> never {
    loop {
        _ = down.try_push(1)
        _ = words.try_push(5)
        _ = words.try_pop()
        _ = up.try_pop()
        _ = up2.try_pop()
    }
}
