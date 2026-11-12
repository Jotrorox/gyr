// mote: ir --verify --after flatten --target rp2040
// The priority executors' built-ins before async lowering expands them
// (docs/exec.md §15.3): take_level, poll_level, pend_top, levels_start
// and top of exec.event, and hal.cpu's mask_to and unmask_to (§15.4),
// which the backend selects (BASEPRI on the M33, PRIMASK on the M0+).
use exec.event
use hal.cpu

fn main() -> never {
    event.levels_start()
    let s = cpu.mask_to(0x40)
    let m = event.take_level(1)
    event.poll_level(1, m)
    cpu.unmask_to(s)
    if event.top() == 1 {
        event.pend_top()
    }
    loop {}
}
