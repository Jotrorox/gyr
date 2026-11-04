// mote: ir --after lower --verify
// A call of a `-> never` function ends its block with `trap unreachable`;
// `main() -> never` is one loop, and dead code after a diverging
// statement is dropped.
fn halt() -> never { loop {} }

fn check(x: u8) -> u8 {
    if x == 0 { halt() }
    x
}

fn give_up(x: u8) -> u8 {
    halt()
}

fn main() -> never {
    var n: u8 = 0
    loop {
        n = check(n +% 1)
    }
}
