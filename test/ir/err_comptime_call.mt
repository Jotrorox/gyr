// mote: ir --after lower
// A #[comptime] function runs only in the interpreter (docs/comptime.md
// §7): a call the IR would have to lower is refused at the call.
#[comptime]
fn square(x: u8) -> u8 { x * x }

const NINE: u8 = square(3)

fn main() -> u8 {
    square(4) // error@+0: 'square' is #[comptime]: it runs only at compile time, and this call is not inside a comptime evaluation
}
