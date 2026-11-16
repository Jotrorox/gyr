// mote: check --layout
// A c-layout struct is laid out by the target's C ABI (docs/cabi.md §3),
// here avr-gcc's, where every alignment is 1:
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
