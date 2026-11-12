// mote: build --sim
// f64 has no FPU on any part and no software floating point
// (docs/ir.md §2.6): a clear error, even on the RP2350.
fn half(x: f64) -> f64 { x / 2.0 }

fn main() {
    // error@+1: f64 (no part has a double-precision FPU, and there is no software floating point) is not supported by the Phase 1 IR
    let y = half(3.0)
}
