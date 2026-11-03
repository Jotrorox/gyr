// mote: check
// A name is defined once per module, whatever kind of item it is, and
// once per parameter list, pattern, field list and variant list.

fn read() -> u8 { 0 }
// error@+1: duplicate definition of 'read'
struct read { x: u8 }
const LIMIT = 1
// error@+1: duplicate definition of 'LIMIT'
static LIMIT: u8 = 2

// error@+1: duplicate definition of 'a'
fn f(a: u8, a: u8) -> u8 { a }

// error@+1: duplicate definition of 'T'
fn g<T, T>(x: T) {}

// error@+1: duplicate definition of 'x'
struct Point { x: i16, x: i16 }

// error@+1: duplicate definition of 'Red'
enum Color { Red, Green, Red }

fn h() {
    // error@+1: duplicate definition of 'p'
    let (p, p) = (1, 2)
    // Rebinding in a later statement is not a duplicate.
    let q = 1
    let q = q + 1
}
