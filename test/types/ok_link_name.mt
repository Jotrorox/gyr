// mote: check --host macos-aarch64
// #[link_name("sym")] binds an extern function to another C symbol
// (docs/cabi.md §4.1), so that several Mote signatures name one C
// function, as the Metal backend's calls of objc_msgSend do; on a block it
// binds each function in it, and a function's own wins.

#[link_name("objc_msgSend")]
extern "C" {
    fn msg(obj: usize, sel: usize) -> usize
    fn msg_f64(obj: usize, sel: usize) -> f64
    #[link_name("sel_registerName")]
    fn sel_of(name: &u8) -> usize
}

extern "C" {
    #[link_name("strlen")]
    fn length_of(s: &u8) -> usize
}

static NAME: [u8; 6] = "alloc\0"

fn main() -> u8 {
    let s = sel_of(&NAME[0])
    let _ = msg(s, s)
    let _ = msg_f64(s, s)
    if length_of(&NAME[0]) == 5 { 0 } else { 1 }
}
