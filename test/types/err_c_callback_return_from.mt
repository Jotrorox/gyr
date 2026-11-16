// mote: check
// A #[c_callback] fn is a boundary of `return … from` (docs/calls.md
// §5.2): C's frames lie between it and any call of the function named.
extern "C" fn run(f: fn(u32) -> u32) -> u32
#[c_callback]
// error@+1: 'return ... from outer' cannot cross the #[c_callback] fn 'cb' (cb): C called it, and C's frames lie between it and any call of 'outer'
fn cb(x: u32) -> u32 {
    if x == 0 { return 9 from outer }
    x
}
fn outer() -> u32 { run(cb) }
