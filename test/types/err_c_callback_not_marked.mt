// mote: check
// Only a #[c_callback] fn is handed to C, by its name (docs/cabi.md §6).
extern "C" fn each(f: fn(u32) -> u32)
fn plain(x: u32) -> u32 { x }
fn go() {
    // error@+1: argument 'f' of each is a function C will call: only a fn marked #[c_callback] can be passed, by its name
    each(plain)
}
