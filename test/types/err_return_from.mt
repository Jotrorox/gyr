// mote: check
// The value of `return e from f` has f's result type, or the error type
// of f's Result (docs/calls.md §5); anything else is named with both.
enum E { Bad }
fn step(x: u8) -> u8 {
    // error@+1: 'return ... from load' needs Result<u8, E> or its error E, found bool
    if x == 0 { return true from load }
    x
}
fn load(x: u8) -> Result<u8, E> { Ok(step(x)) }
