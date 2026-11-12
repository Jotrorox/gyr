// mote: build --sim
// The RP2040's Cortex-M0+ has no FPU (CAPS.fpu32 is false): f32 is an
// error there (docs/ir.md §2.6), as on the AVR parts.
// error@+1: f32 on a part without a single-precision FPU (CAPS.fpu32) is not supported by the Phase 1 IR
static var level: f32 = 0.5

fn main() {
    level = level * 2.0
}
