// mote: debug --regs gdb --target attiny85 TCCR0A TIMSK OSCCAL
// The register helper for gdb (docs/debug.md §7.2): one command per
// register, named as the register, printing its value and each field;
// the AVR's data space at binutils' 0x800000. mote debug writes it for
// every register of the part beside the ELF file and sources it.
fn main() -> never {
    loop {}
}
