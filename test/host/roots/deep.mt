// mote: check --host macos-aarch64
// A recursion with no end (docs/host.md §13.2): with --check-roots, main's
// stack is unbounded (a cycle in the calls), so it is 8 MB with a guard of
// 64 KB below it, and the recursion runs into the guard: the SIGSEGV
// handler names the main stack in the trap's line.
static var DEPTH: u32 = 0

#[recursive(max_depth = 1000)]
fn down(n: u32) -> u32 {
    var pad: [u32; 16] = [n; 16]
    DEPTH = DEPTH + 1
    pad[n % 16] + down(n + 1)
}

fn main() -> u8 {
    down(0) as u8
}
