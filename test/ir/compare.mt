// mote: ir --after lower --verify
// Comparisons give bool and are signed or unsigned by the operands' type;
// && and || short-circuit through blocks; if gives a value through one
// register written on both paths (no phi).
fn max(a: i8, b: i8) -> i8 { if a > b { a } else { b } }
fn clamp(x: u16, lo: u16, hi: u16) -> u16 {
    if x < lo {
        lo
    } else if x >= hi {
        hi
    } else {
        x
    }
}
fn between(x: u8) -> bool { x >= 10 && x <= 20 }
fn outside(x: u8) -> bool { !(x > 3) || x == 9 }
fn same(a: bool, b: bool) -> bool { a != b }
fn sign(x: i32) -> i8 {
    var s: i8 = 0
    if x < 0 { s = -1 }
    if x > 0 { s = 1 }
    s
}
