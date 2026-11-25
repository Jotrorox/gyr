// mote: check --host macos-aarch64
// A reference kept across a pop (docs/host.md §13.3, Phase 4 task 72): root
// inference refuses it (T1, docs/roots.md §5). test/host/roots/run.sh builds
// it with --no-root-check, which silences the pass's rules and keeps what it
// found, and --check-roots: the store through r is checked against the
// current extent of its root, the elements of xs below its length, and
// traps naming the place, the root and what it hits (still below the data
// stack's top: pop changes the length only).
fn main() -> u8 {
    var xs: [u32; >..<] = [1, 2, 3]
    let r = &mut xs[2]
    xs.pop()
    // error@+1: 'r' is used after local 'xs' was truncated on line 12
    r = 7
    xs.len() as u8
}
