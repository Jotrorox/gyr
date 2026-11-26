// mote: build --sim
// f64 needs the capability fpu64, which no part has, and there is no
// software floating point (docs/ir.md §2.6, docs/simd.md §10): a clear
// error naming the capability, even on the RP2350.
fn half(x: f64) -> f64 { x / 2.0 }

fn main() {
    // error@+1: f64 (it needs the capability fpu64, which no part has, and there is no software floating point) is not supported by the Phase 1 IR
    let y = half(3.0)
}
