// mote: check --host macos-aarch64
// A C call with a lying #[stack_bound] (docs/host.md §13.2, Phase 4 task 72):
// libSystem's realpath keeps its path buffers on the stack (between 4 and 8 KB
// where this golden was made: a bound of 4096 still traps, 8192 returns), and
// the declaration says 64 bytes. With --check-roots
// main's stack is sized from main's frame, that bound and 256 bytes more, so
// realpath runs past its end into the guard below, and the SIGSEGV handler
// names the main stack. With an honest bound (8 KB) it returns 47, the '/'
// it resolves "/" to. macOS only: a Linux image is static and has no C.
extern "C" {
    #[stack_bound(64)]
    fn realpath(path: &[u8; 2], out: &mut [u8; 1024]) -> *mut u8
}

static PATH: [u8; 2] = [47, 0]
static var BUF: [u8; 1024] = [0; 1024]

fn main() -> u8 {
    let r = realpath(&PATH, &mut BUF)
    if r.is_null() { 1 } else { BUF[0] }
}
