// mote: ir -v --after async
// Lowering on demand (docs/passes.md §1): a construct the Phase 1 IR
// cannot lower is reported only in a function an entry point reaches.
// `scale` uses floating point and nothing calls it, so `mote ir` succeeds;
// `mote ir --after lower` (the eager lowering of task 11) reports it.
fn scale(x: f32) -> f32 { x * 2.0 }

fn grow() -> usize {
    var g: [u8; >..] = []
    g.len
}

fn main() -> never {
    var n: u8 = 0
    loop { n +%= 1 }
}
