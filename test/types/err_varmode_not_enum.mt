// mote: check
// '..' after a type names the variable mode of an enum (docs/enums.md §1).
struct P { x: u8 }

// error@+1: '..' makes the variable mode of an enum, and P is not one
fn f(p: &P..) {}
