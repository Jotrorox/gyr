// mote: ir --verify --target rp2040
// Two programs linked (docs/cores.md §2): core 0's fn main, its start-up
// hook and the manifest's start method core_launch (flagged launch),
// then the block of core 1 (core(1)), whose functions are named core1.F.
// hal.cpu's sev, wfe and fence between the cores (docs/cores.md §5): the
// backend's sev, wfe and dmb.
use hal.cpu

static var TURN: u32 = 0
static var SEEN: u32 = 0

fn wait_turn(k: u32) {
    while TURN != k {
        cpu.wfe()
    }
}

core 1 {
    loop {
        SEEN += 1
        cpu.fence()
        cpu.sev()
    }
}

fn main() -> never {
    loop {
        wait_turn(1)
        TURN = 0
    }
}
