// mote: stack --sim --target attiny85
// Recursion with #[recursive(max_depth = N)] (docs/stack.md §2, §3): at
// most N activations of the function are on the stack at once, so the
// component's depth is N × (its frame and the stack arguments it pushes),
// plus the deepest call out of it. `fact` calls itself; `even` and `odd`
// call each other, each with its own bound: even(10) runs 6 activations
// of even and 5 of odd.
// recursive.run.sim checks the watermark against the bound.
static var n: u8 = 5
static var out: u16 = 0

#[recursive(max_depth = 6)]
fn fact(k: u8) -> u16 {
    if k < 2 { 1 } else { (k as u16) *% fact(k - 1) }
}

#[recursive(max_depth = 6)]
fn even(k: u8) -> bool {
    if k == 0 { true } else { odd(k - 1) }
}

#[recursive(max_depth = 5)]
fn odd(k: u8) -> bool {
    if k == 0 { false } else { even(k - 1) }
}

fn main() {
    out = fact(n) +% (if even(n +% n) { 1 } else { 0 })
}
