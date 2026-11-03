// mote: check
// A method's receiver borrowed from a local cannot leave the function.
struct Counter { n: u8 }

fn peek(c: &Counter) -> &u8 { &c.n }

fn fresh() -> &u8 {
    let c = Counter { n: 0 }
    // error@+1: cannot return a reference to local 'c' from 'fresh': it ends when 'fresh' returns
    c.peek()
}
