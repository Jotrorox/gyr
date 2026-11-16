// mote: build --target rv32full -o /dev/null
// The Cortex-M private peripheral bus on a RISC-V part (docs/rv32.md §4):
// the RP2040's registers name SysTick, which an RV32 core does not have,
// so an access there is an error; NVIC_ISER's words are IRQ_ENABLES'
// and mean the controller's enables.
fn main() -> never {
    // error@+1: an access to 0xE000E014, in the Cortex-M private peripheral bus (SysTick, the NVIC, the SCB), is not supported by the RV32 backend: a RISC-V core has none
    SYST_RVR.reload = 1000
    loop {}
}
