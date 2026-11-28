// mote: ir --after inline --target attiny85
// #[noinline] (docs/passes.md §9): a function called once, which the
// inliner would copy into its caller, stays a call; its neighbour without
// the attribute is copied in.

#[noinline]
fn kept(x: u8) -> u8 {
    x +% 3
}

fn copied(x: u8) -> u8 {
    x +% 5
}

static var OUT: u8 = 0

fn main() -> never {
    OUT = kept(OUT) +% copied(OUT)
    loop {}
}
