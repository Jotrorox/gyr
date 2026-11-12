// mote: stack --sim
// Recursion with #[recursive(max_depth = N)] on the RP2040 (docs/stack.md
// §3, §10): the component's depth is N × (each activation's frame) plus
// the deepest call out of it. recursive.run.sim checks the watermark.
static var n: u32 = 5
static var out: u32 = 0

#[recursive(max_depth = 6)]
fn fact(k: u32) -> u32 {
    if k < 2 { 1 } else { k *% fact(k - 1) }
}

#[recursive(max_depth = 6)]
fn even(k: u32) -> bool {
    if k == 0 { true } else { odd(k - 1) }
}

#[recursive(max_depth = 5)]
fn odd(k: u32) -> bool {
    if k == 0 { false } else { even(k - 1) }
}

fn main() {
    out = fact(n) +% (if even(n +% n) { 1 } else { 0 })
}
