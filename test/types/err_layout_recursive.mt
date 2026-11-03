// mote: check
// error@+1: struct 'A' contains itself by value, so it has no size; use a relative link
struct A { x: u8, next: A }
