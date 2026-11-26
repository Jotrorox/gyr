// mote: check --host macos-aarch64
// A library with a data stack (docs/export.md §11.3): the first call of an
// export reserves it, as an image's _start would. Built as a .dylib and a .so
// by test/hw/host/run.sh and called from C (test/hw/host/stack.c).

// The sum of the squares below n, through a growing array.
pub extern "C" fn mote_sum_squares(n: u32) -> u64 {
    var xs: [u64; >..] = []
    for i in 0..n { xs.push((i as u64) * (i as u64)) }
    var s: u64 = 0
    for x in xs { s = s + x }
    s
}
