// mote: check --layout --target rp2040
// packed drops padding; c keeps C's (the AAPCS here, docs/cabi.md §3).
struct P packed { a: u8, b: u32 }
struct R c { ctrl: u32, flag: u8 }
