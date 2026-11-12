// mote: debug --regs lldb --target rp2350 UART0_CR NOPE
// The register helper for lldb (docs/debug.md §7.2): lldb's command files
// have no printf, so an alias per register reads it and an alias per
// field prints that field. A register the part does not have is an error.
fn main() -> never {
    loop {}
}
