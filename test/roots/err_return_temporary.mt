// mote: check
// A borrowed temporary ends with its block.
struct Pair { a: u8, b: u8 }

fn make() -> Pair { Pair { a: 1, b: 2 } }

fn bad() -> &Pair {
    // error@+1: cannot return a reference to a temporary from 'bad': it ends when 'bad' returns
    &make()
}
