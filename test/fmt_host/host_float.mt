// mote: check --target rp2350
// std.fmt.float (f64 and f32) and std.fmt.decode type-checked, and through
// test/ir_corpus.sh lowered and verified; on the RP2350 until the host
// backends take `mote check --host` (Phase 4 task 78). The shortest
// round-trip vectors, float_vectors.txt beside this case, are what
// std/fmt/tests/float_decode.mt checks.
use std.fmt.float
use std.fmt.decode

static var LAST_LEN: usize = 0

fn format_samples(x: f64, y: f32) -> usize {
    var buf: [u8; 64] = [0; 64]
    let n1 = float.format_f64(x, &mut buf)
    let n2 = float.format_f32(y, &mut buf)
    let n3 = decode.format_time(42000000, &mut buf)
    n1 + n2 + n3
}

fn main() {
    LAST_LEN = format_samples(3.141592653589793, 0.1)
}
