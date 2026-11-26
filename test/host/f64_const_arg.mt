// mote: check --host linux-x86_64
// f64 and f32 constants passed as arguments arrive whole in their XMM
// registers on x86-64 (docs/x64.md §5): each 64-bit pattern goes through a
// 64-bit immediate and movq, an f32's through movd. The callee is a
// function value, so nothing folds the constants into it; main returns 0
// when every sum is right. The x86-64 draft once loaded an f64 constant
// with a 32-bit move, so hypot(3.0, 4.0) through an import saw 0.0.
static var out: f64 = 0.0
static var outf: f32 = 0.0

fn add3(a: f64, b: f64, c: f64) -> f64 { a + b * 2.0 + c * 4.0 }

fn addf(a: f32, b: f32) -> f32 { a + b }

fn main() -> u8 {
    let f = add3
    let g = addf
    out = f(3.0, 0.25, -1.5)
    if out != -2.5 { return 1 }
    outf = g(1.5, 2.25)
    if outf != 3.75 { return 2 }
    out = add3(123456789.125, 0.0, 0.0)
    if out != 123456789.125 { return 3 }
    0
}
