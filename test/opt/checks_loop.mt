// mote: size -v --checks
// Task 12's done criterion: a loop over a [u8; 16] indexed by 0..16 keeps
// no check (docs/passes.md §5). The loop's branch narrows i to 0..=15 on
// the way into the body, so `a[i]` is in bounds, and the wrapping sum
// needs no overflow check. -v shows the one check lowering made, removed.
fn sum(a: &[u8; 16]) -> u8 {
    var s: u8 = 0
    for i in 0..16 {
        s = s +% a[i]
    }
    s
}

fn main() -> never {
    let buf: [u8; 16] = [0; 16]
    let t = sum(&buf)
    loop {}
}
