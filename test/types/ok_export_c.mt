// mote: check
// Exported functions (docs/export.md §1): pub extern "C" fn with a body,
// whose signature crosses (docs/cabi.md §2); one may be handed to C for a
// fn parameter as a #[c_callback] fn may.
struct Pair c {
    lo: u16,
    hi: u32,
}

extern "C" {
    fn each(data: &[u8], f: fn(u32) -> u32) -> u32
}

pub extern "C" fn mote_crc8(data: &[u8]) -> u8 {
    var c: u8 = 0
    for b in data {
        c = c ^ b
    }
    c
}

pub extern "C" fn mote_split(v: u32) -> Pair {
    Pair { lo: v as u16, hi: v >> 16 }
}

pub extern "C" fn mote_store(p: &mut u32, q: ?&Pair, r: *u8) {
    p = 7
}

pub extern "C" fn mote_step(x: u32) -> u32 { x + 1 }

pub extern "C" fn mote_each(data: &[u8]) -> u32 { each(data, mote_step) }
