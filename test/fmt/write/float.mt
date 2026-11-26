// mote: test --target rp2350
// fmt.write's f32 conversion (use fmt.float) on a part with a single-precision FPU (docs/
// fmt.md §11.3): the shortest text that reads back as the same f32, by
// fmt.ryu from the bits float.f32_bits computes, in the RP2350's simulator.
use fmt
use fmt.float
use str

fn is(v: f32, want: &[u8]) -> bool {
    var buf: [u8; 24] = [0; 24]
    match fmt.write(&mut buf, "{}", v) {
        Ok(n) => str.eq(&buf[0..n], want),
        Err(_) => false,
    }
}

#[test]
fn simple_values() {
    let one: f32 = 1.0
    let tenth: f32 = 0.1
    let big: f32 = 16777216.0
    assert(is(one, "1.0"))
    assert(is(-one, "-1.0"))
    assert(is(tenth, "0.1"))
    assert(is(tenth * 3.0, "0.3"))
    assert(is(big, "16777216.0"))
    assert(is(big * big, "281474980000000.0"))   // 2^48: eight digits, then zeros
    assert(is(big * big * big, "4.7223665e21"))
}

#[test]
fn bits_of_every_kind() {
    let zero: f32 = 0.0
    let one: f32 = 1.0
    assert(float.f32_bits(one) == 0x3F80_0000)
    assert(float.f32_bits(-zero) == 0x8000_0000)
    assert(float.f32_bits(one / zero) == 0x7F80_0000)
    assert(float.f32_bits(zero / zero) == 0x7FC0_0000)
    var tiny: f32 = 1.0
    for _ in 0..149 { tiny = tiny * 0.5 }
    assert(float.f32_bits(tiny) == 1)
    assert(is(tiny, "1e-45"))
    assert(is(one / zero, "inf"))
    assert(is(zero / zero, "NaN"))
}

#[test]
fn in_a_sentence() {
    var line: [u8; 32] = [0; 32]
    let t: f32 = 21.25
    let n = fmt.write(&mut line, "t = {} C, ok {}", t, true).unwrap_or(0)
    assert(str.eq(&line[0..n], "t = 21.25 C, ok true"))
}
