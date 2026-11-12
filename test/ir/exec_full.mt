// mote: ir --verify --after flatten --target rp2040
// The full executor's built-ins before async lowering expands them
// (docs/exec.md §14.2): wake_bits and take_ready on the ready mask, the
// timer queue's tq_when, tq_set_when, tq_who and tq_set_who (in
// exec.event.schedule), hal.cpu's mask and unmask, and Atomic's or and and
// (docs/exec.md §12).
use exec.event
use hal.cpu

static A: Atomic<u8> = Atomic.new(0)

fn main() -> never {
    let s = cpu.mask()
    A.or(0x81)
    A.and(0x0F)
    cpu.unmask(s)
    event.wake_bits(3)
    let m = event.take_ready()
    event.schedule(m)
    loop {}
}
