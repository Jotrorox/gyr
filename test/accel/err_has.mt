// mote: check --target rp2350
// hw.has takes an accelerated trait (docs/accel.md §7): UartTx is a trait
// of hal.traits, which states no ACCEL (a name that is no trait at all
// is err_has_type.mt's).
use hal.traits.UartTx
use std.hw

// error@+1: hw.has takes an accelerated trait, as in hw.has(Sha256): a trait of a module of the standard library that states its ACCEL (docs/accel.md §7)
const UART: bool = comptime hw.has(UartTx)

fn main() -> never {
    loop {}
}
