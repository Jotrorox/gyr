// mote: debug --dry-run --sim --target rp2040 --debugger lldb
// mote debug --sim (docs/debug.md §7.1, §9): the program built for the
// simulator, which mote debug starts with --gdb on a free port of
// localhost, and lldb connected to it.
fn main() -> never {
    var n: u32 = 0
    loop {
        n +%= 1
        RESETS_RESET = n
    }
}
