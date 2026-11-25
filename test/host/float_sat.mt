// mote: build --host linux-aarch64 --asm
// `as` from a float to an integer narrower than 32 bits saturates to the
// target's range (docs/ir.md §2.6): after fcvtzu/fcvtzs, which saturate to
// 32 bits, a cmp and csel clamp to 255 (u8) and to -128..127 (i8). The
// AArch64 backend once only truncated, so 490.0 as u8 was 234
// (test/thumb/v8m/f32.run.sim in the native corpus).
static var x: f32 = 490.0

fn main() -> u8 {
    let a = x as u8
    let b = -x as i8
    if b != -128 { return 1 }
    a
}
