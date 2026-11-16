// mote: check --layout --target rp2040
// A c-layout struct is laid out by the target's C ABI (docs/cabi.md §3),
// here the AAPCS of the RP2040:
// fields at their C alignment, raw pointers, a nested c struct, an array,
// the size rounded up to the alignment.
struct In c { a: u8, b: u16 }
struct Out c {
    flag: bool,
    inner: In,
    p: *u8,
    q: *mut In,
    tail: [u16; 3],
    last: u8,
    big: u64,
}
