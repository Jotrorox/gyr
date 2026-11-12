// mote: debug --dry-run --target rp2350 --debugger arm-none-eabi-gdb --connect localhost:3333
// What mote debug would run (docs/debug.md §7.1): the program built (its
// ELF file beside the image), gdb with an init script that loads it,
// sources the register helper, connects to the gdb server --connect names
// and breaks at main. --dry-run builds in a directory of its own and runs
// nothing.
fn main() -> never {
    var n: u32 = 0
    loop {
        n +%= 1
        RESETS_RESET = n
    }
}
