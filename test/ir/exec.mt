// mote: ir --after reach --target attiny85 --verify
// The micro executor's built-ins (docs/ir.md §4, docs/exec.md §2) as
// lowering makes them, before the passes: exec.micro.run's slots, poll,
// cli, sei and cpu_sleep; pending, the leaf future a wait written in Mote
// suspends on; hal.power's boot (the boot record wake_cause reads); and
// Atomic.swap.
use exec.event
use hal.power

static FLAG: Atomic<bool> = Atomic.new(false)

async fn main() {
    await event.pending()
    if FLAG.swap(false) {
        let c = power.wake_cause()
    }
}
