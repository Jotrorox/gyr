// mote: check
// A FIFO-form Spsc whose producer awaits room is woken by its consumer's
// doorbell, a word the other way: here into the FIFO from core 1 to core
// 0 that `up` carries its values on, and core 1's awaited push on `up` the
// same the other way (docs/cores.md §5), which the waiting
// end would drain. fifo2.mt sends with try_push instead.
use sync.Spsc

static down: shared Spsc<u32, 8> = Spsc.new()
// error@+2: 'down' and 'up' both need the SIO FIFO from core 0 to core 1: a Spsc of elements of at most 4 bytes (N at most 8) runs on it, and an awaited end of a ring Spsc, a Channel or a Watch rings the other core through it; the FIFO has one such user per direction (docs/cores.md §5)
// error@+1: 'down' and 'up' both need the SIO FIFO from core 1 to core 0: a Spsc of elements of at most 4 bytes (N at most 8) runs on it, and an awaited end of a ring Spsc, a Channel or a Watch rings the other core through it; the FIFO has one such user per direction (docs/cores.md §5)
static up: shared Spsc<u32, 8> = Spsc.new()

core 1 {
    async fn main() -> never {
        loop {
            let w = await down.pop()
            await up.push(w)
        }
    }
}

async fn main() -> never {
    var n: u32 = 1
    loop {
        await down.push(n)
        n += 1
        _ = await up.pop()
    }
}
