// mote: check --comptime
// An infinite loop stops at the budget, and the message says what the
// budget is. Each evaluation has its own: the constants around SPIN are
// unaffected.
fn spin() -> u8 {
    // error@+1: comptime evaluation exceeded its budget of 1000 steps; raise 'budget' under [comptime] in mote.toml if the work is intended
    loop {}
}

const BEFORE: u8 = 1
const SPIN: u8 = comptime spin()
const AFTER: u8 = 2
