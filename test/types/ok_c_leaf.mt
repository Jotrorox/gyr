// mote: check
// #[c_leaf] on an extern "C" function or its block (docs/cabi.md §7): the
// C code calls no #[c_callback] fn, so mote stack adds none below it.
extern "C" {
    #[c_leaf]
    fn now_ticks() -> u32
}
#[c_leaf]
extern "C" {
    fn plain_add(a: u32, b: u32) -> u32
}
#[c_callback]
fn on_event(n: u32) -> u32 { n + now_ticks() }
fn main() -> never {
    let _ = plain_add(1, 2)
    loop {}
}
