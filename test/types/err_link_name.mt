// mote: check --host macos-aarch64
// #[link_name] takes a C identifier in a string (docs/cabi.md §4.1).

extern "C" {
    // error@+1: #[link_name] takes the C symbol, a C identifier in a string: #[link_name("objc_msgSend")]
    #[link_name("objc msgSend")]
    fn msg(obj: usize, sel: usize) -> usize
}

fn main() -> u8 {
    let _ = msg(0, 0)
    0
}
