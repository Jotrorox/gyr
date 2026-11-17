// mote: check --manifest --target rp2350-riscv
// The RP2350's RISC-V core section (docs/manifest.md §24.10, Phase 3 task
// 49): core.riscv.mt loaded in place of core.mt, beside the files both
// core sections share. The dump: the part as rp2350-riscv (Rv32, no FPU in
// its capabilities), RISCV with Hazard3's ISA and Xh3irq, LAUNCH's start
// method and the two cores' stacks, the NVIC words of IRQ_ENABLES and the
// watchdog's RESET, the UF2 family 0xE48BFF5A, the IMAGE_DEF with the
// RISC-V flag and the ENTRY_POINT item, VECTORS from "RESET" with source n
// at 1 + n, and manifest.mt's blocks, pins, clock tree and registers.
fn main() -> never {
    loop {}
}
