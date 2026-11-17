// mote: check --manifest --target rp2350
// The RP2350's Arm core section (docs/manifest.md §20, §24.10): core.mt,
// the default, beside the files both core sections share (manifest.mt,
// regs.mt). The dump is the one the single manifest file gave before the
// RISC-V core section split it: CORTEX, the 67 vectors, IMAGE_DEF, UF2,
// SWD and manifest.mt's blocks, pins, clock tree and registers.
fn main() -> never {
    loop {}
}
