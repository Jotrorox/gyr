// mote: check
// #[link("NAME")] on an extern "C" block and on one function of another
// (docs/cabi.md §1.1): the library of [c] shared each is imported from,
// which a Windows image's import table names; the block's applies to each
// of its functions.
#[link("user32")]
extern "C" {
    fn GetDoubleClickTime() -> u32
    fn MessageBeep(kind: u32) -> i32
}

extern "C" {
    #[link("ucrt")]
    fn abs(v: i32) -> i32
}

fn main() -> never {
    let _ = GetDoubleClickTime()
    let _ = MessageBeep(0)
    let _ = abs(-1)
    loop {}
}
