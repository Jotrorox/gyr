// mote: ir --verify --target rp2350
// f32 on a part with CAPS.fpu32 (docs/ir.md §2.6), verified after every
// pass: constants as their numbers (a call's argument and a static's
// initial value as the bits), add, sub, mul, div with no checks, neg,
// comparisons, the conversions both ways, and the folds lowering makes:
// -2.5 and 3 as f32 at once.
static var level: f32 = 0.25
static var out: i16 = 0

fn scale(x: f32, k: f32) -> f32 {
    let y = x * k - level / 4.0
    if y > 100.0 { -y } else { y + -2.5 }
}

fn main() -> never {
    loop {
        let n: i32 = out as i32
        level = scale(n as f32, 3 as f32)
        out = level as i16
        if level < 2.0 { out = out +% 1 }
    }
}
