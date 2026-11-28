// mote: ir --verify --after speed
// A recursive function's base case at its own calls (docs/passes.md §9,
// step 1c): leaf's entry tests its parameter and returns without a call,
// so each of its own calls (after step 1b copied its body once) tests the
// argument and runs the base case in place, the call made only where the
// callee would not return at once. The second check of `n - 1`, made in
// a block the first one's dominates, goes (docs/host.md §17,
// pass_checkdom).
static var N: u32 = 9

#[recursive(max_depth = 16)]
fn leaf(n: u32) -> u32 {
    if n == 0 { return 1 }
    leaf(n - 1) +% leaf(n - 1)
}

fn main() -> u8 {
    leaf(N) as u8
}
