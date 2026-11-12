// mote: check
// Where a variable-mode value may live (docs/enums.md §1, §3): a
// [E..; ..N] field of a struct and a static one, a growing one pushed
// through a &mut parameter (one instance per data stack), a slice
// parameter &[E..] taking any of them, an Option<&E..>, a generic enum
// in the variable mode, an enum without payloads (one byte a value, no
// size table) and a fixed-mode enum inside a payload.
enum Color { Red, Green, Blue }
enum Val<T> { One(T), Two(T, T), Paint(Color) }
enum Op { Nop, Jump, Halt }

struct Program {
    id: u8,
    ops: [Op..; ..16],
}

static var vals: [Val<u16>..; ..32] = []

fn total(xs: &[Val<u16>..]) -> u16 {
    var t: u16 = 0
    for v in xs {
        match v {
            Val.One(a) => {
                t += a
            }
            Val.Two(a, b) => {
                t += a + b
            }
            Val.Paint(c) => {
                if c == Color.Blue {
                    t += 100
                }
            }
        }
    }
    t
}

fn first_two(xs: &[Val<u16>..]) -> ?&Val<u16>.. {
    for v in xs {
        match v {
            Val.Two(_, _) => return Some(v),
            _ => {}
        }
    }
    None
}

fn fill(to: &mut [Val<u16>..; >..], n: u16) {
    to.push(Val.One(n))
    to.push(Val.Two(n, n))
}

fn halts(p: &Program) -> u8 {
    var h: u8 = 0
    for o in &p.ops {
        match o {
            Op.Halt => {
                h += 1
            }
            _ => {}
        }
    }
    h
}

fn main() {
    var p = Program { id: 1, ops: [] }
    assert(p.ops.push(Op.Nop).is_some())
    assert(p.ops.push(Op.Jump).is_some())
    assert(p.ops.push(Op.Halt).is_some())
    assert(p.ops.byte_len() == 3 && p.id == 1)
    assert(halts(&p) == 1)
    assert(vals.push(Val.One(5)).is_some())
    assert(vals.push(Val.Paint(Color.Blue)).is_some())
    assert(vals.push(Val.Two(1, 2)).is_some())
    assert(vals.byte_len() == 3 + 2 + 5)
    assert(total(&vals) == 108)
    match first_two(&vals) {
        Some(v) => {
            match v {
                Val.Two(a, b) => assert(a == 1 && b == 2),
                _ => assert(false),
            }
        }
        None => assert(false),
    }
    var grown: [Val<u16>..; >..] = []
    fill(&mut grown, 3)
    fill(&mut grown, 4)
    assert(grown.byte_len() == 16)
    assert(total(&grown) == 3 + 6 + 4 + 8)
}
