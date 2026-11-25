// mote: check --host macos-aarch64
// A C call that writes past a growing array (docs/host.md §13.1, §13.2):
// libSystem's memset is handed the first element of xs and told to clear a
// megabyte. Its stores are C's, which no root check sees; they run off the
// end of the array's data stack into the guard page above it, and the
// SIGSEGV handler names data stack 0. macOS only: a Linux image has no C.
extern "C" {
    #[stack_bound(256)]
    fn memset(p: &mut u8, c: i32, n: usize) -> *mut u8
}

fn main() -> u8 {
    var xs: [u8; >..] = [1, 2, 3, 4]
    let p = memset(&mut xs[0], 0, 1 << 20)
    if p.is_null() { 1 } else { xs[0] }
}
