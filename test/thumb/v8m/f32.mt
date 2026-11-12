// mote: build --sim --asm
// f32 on the Cortex-M33's FPU (docs/thumb.md §6.11, docs/ir.md §2.6): the
// values in core registers, each operation through s0 and s1 (VADD.F32,
// VSUB.F32, VMUL.F32, VDIV.F32), neg as an EOR of the sign bit, compares
// as VCMP.F32 and VMRS with NaN unordered, conversions by VCVT (toward
// zero, saturating). The reset handler turns the FPU on (CPACR) because
// the image uses it. f32.run.sim checks every result's bits.
static var r: [f32; 6] = [0.0; 6]
static var c: [u8; 6] = [0; 6]
static var k: [i32; 5] = [0; 5]
static var n: i32 = -7

fn poly(x: f32, y: f32) -> f32 {
    x * x - y / 4.0 + 0.5
}

fn order(a: f32, b: f32) -> u8 {
    var m: u8 = 0
    if a == b { m = m | 1 }
    if a != b { m = m | 2 }
    if a < b { m = m | 4 }
    if a <= b { m = m | 8 }
    if a > b { m = m | 16 }
    if a >= b { m = m | 32 }
    m
}

fn main() {
    let x = n as f32
    r[0] = poly(x, 2.0)
    r[1] = -r[0]
    r[2] = x / 0.0
    r[3] = r[2] - r[2]
    let one: f32 = 1.0
    r[4] = one / 3.0
    r[5] = (n as f32) * 0.1
    c[0] = order(1.0, 2.0)
    c[1] = order(2.0, 2.0)
    c[2] = order(r[3], 1.0)
    c[3] = order(r[1], 0.0)
    c[4] = order(r[2], 1000000000000.0)
    c[5] = order(-0.0, 0.0)
    k[0] = r[0] as i32
    k[1] = r[1] as i32
    k[2] = r[2] as i32
    k[3] = (r[3] as u8) as i32 + (r[5] as u8) as i32 + ((r[0] * 10.0) as u8) as i32
    k[4] = ((r[1] * 10.0) as i8) as i32
}
