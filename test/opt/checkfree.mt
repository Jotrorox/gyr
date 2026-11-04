// mote: ir
// #[checkfree] (docs/passes.md §6): a kernel that still has a check after
// check elimination is refused, at the check, naming what is not proven.
// The index `i` depends on the data, so nothing bounds it below 16; the
// sum in the loop wraps and the loop's own indexing is proven, so those
// are not reported.
#[checkfree]
fn kernel(buf: &[u8; 16], idx: &[u8; 4]) -> u8 {
    var s: u8 = 0
    for k in 0..4 {
        let i = idx[k] as usize
        // error@+1: #[checkfree] fn kernel still has a bounds check: index 'i' of 'buf' is not proven in bounds (index 0..=255, length 16)
        s = s +% buf[i]
    }
    s
}

// A kernel can be refused for an overflow check too.
#[checkfree]
fn acc(a: u8, b: u8) -> u8 {
    // error@+1: #[checkfree] fn acc still has an overflow check: 'a + b' is not proven to fit u8 (operands 0..=255 and 0..=255)
    a + b
}

fn main() -> never {
    let buf: [u8; 16] = [0; 16]
    let idx: [u8; 4] = [1, 2, 3, 4]
    let r = kernel(&buf, &idx)
    let t = acc(r, buf[2])
    loop {}
}
