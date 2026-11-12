// mote: debug --dump --target rp2040 --line line.mt:13
// The addresses of one source line (docs/debug.md §8): the first
// instruction of each run of rows of line 13, where a debugger's
// breakpoint by file and line goes. test/debug.sh asks the same of the
// gate's ELF file and stops the simulator there.
fn twice(x: u32) -> u32 {
    x +% x
}

fn main() -> never {
    var n: u32 = 1
    loop {
        n = twice(n) +% 3
        RESETS_RESET = n
    }
}
