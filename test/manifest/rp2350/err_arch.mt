// mote: check --target rp2040-riscv
// --target PART-riscv on a part whose manifest has no RISC-V core section
// (docs/manifest.md §24.10): the RP2040 has its Cortex-M0+ cores only.
fn main() -> never {
    loop {}
}
