// mote: check
// #[link] takes one string, the name of a library of [c] shared
// (docs/cabi.md §1.1).
extern "C" {
    // error@+1: #[link] takes the name of a library of [c] shared: #[link("user32")]
    #[link(user32)]
    fn GetDoubleClickTime() -> u32
}
fn main() -> never {
    let _ = GetDoubleClickTime()
    loop {}
}
