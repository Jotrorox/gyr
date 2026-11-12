// mote: check
// The statics rule (docs/cores.md §3): a plain static that two programs
// reach is an error, naming both programs and a path in each; an
// immutable static two programs read (TABLE) is not.
use hal.gpio

static var COUNT: u32 = 0
static TABLE: [u8; 4] = [1, 2, 3, 4]

fn bump(k: u32) {
    // error@+1: static var 'COUNT' is touched by two programs, core 0 (main -> bump) and core 1 (core.1 -> bump); each core runs a program of its own, so a static belongs to one of them: what two cores share goes through a shared static of sync.Spsc (docs/cores.md §3)
    COUNT += k
}

core 1 {
    loop {
        bump(TABLE[1] as u32)
    }
}

fn main() -> never {
    let led = gpio.pin(GPIO25).output()
    loop {
        bump(TABLE[0] as u32)
        led.toggle()
    }
}
