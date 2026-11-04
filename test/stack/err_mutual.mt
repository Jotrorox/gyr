// mote: stack --sim --target attiny85
// Every function of a cycle needs the bound; the error names the cycle
// (docs/stack.md §2). `ping` has one, `pong` has none.
static var out: u8 = 0

#[recursive(max_depth = 4)]
fn ping(k: u8) -> u8 {
    if k == 0 { 0 } else { pong(k - 1) +% 1 }
}

// error@+1: recursion without a bound: pong calls ping, which calls pong; #[recursive(max_depth = N)] tells mote stack how deep it goes
fn pong(k: u8) -> u8 {
    if k == 0 { 1 } else { ping(k - 1) +% 2 }
}

fn main() { out = ping(3) }
