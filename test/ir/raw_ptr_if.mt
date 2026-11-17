// mote: ir --after mono --verify --target rv32noa
// A reference given where a raw pointer is wanted through an if's arms
// (docs/cabi.md §2): each arm is the element's address, cast to *u8, in
// the RAM instance and in the flash one. It was lowered as a load of the
// byte (the reference read as its target), which the verifier refused and
// the release build passed on: Phase 3 task 64's join handed the C half a
// byte for the passphrase's address.
#[c_callback]
fn mote_cb(p: *u8) -> i32 { if p.is_null() { 0 } else { 1 } }

fn f(a: &[u8], b: &[u8], s: bool) -> i32 {
    mote_cb(if s { &a[0] } else { &b[0] })
}

const K: [u8; 4] = [1, 2, 3, 4]
static var R: [u8; 4] = [0; 4]

fn main() -> never {
    let _ = f(&K, &K, true)
    let _ = f(&R, &R, true)
    loop {}
}
