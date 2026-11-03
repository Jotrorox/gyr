// mote: check
// A declaration error stops checking before signatures and bodies.
// error@+1: field 'n' has type usize, whose size depends on the target; layout wire does not allow it
struct W wire { n: usize }
fn f() -> u8 { true }
