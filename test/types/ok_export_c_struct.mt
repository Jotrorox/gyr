// mote: check
// What an export's signature may name (docs/export.md §1, §4): a c struct
// that reaches itself through a pointer, a raw pointer, a mutable slice,
// bool, isize and never as a result.
struct Node c {
    next: ?&Node,
    value: u32,
}

pub extern "C" fn mote_first(n: ?&Node, raw: *mut u8, out: &mut [u8], on: bool, by: isize) -> u32 {
    match n {
        Some(p) => p.value,
        None => 0,
    }
}

pub extern "C" fn mote_halt() -> never {
    loop {}
}
