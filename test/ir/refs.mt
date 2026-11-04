// mote: ir --after lower --verify
// A local whose address is taken lives in a slot; one that is not stays
// in a register. References are registers carrying their space; reading
// through one is a load, `r = v` with a value stores through it, and
// `&mut` parameters let the callee write the caller's variable.
struct Cell { v: u8 }

fn inc(var x: &mut u8) { x += 1 }
fn read(x: &u8) -> u8 { x +% 0 }
fn set(c: &mut Cell, v: u8) { c.v = v }
fn put(r: &mut u8, v: u8) { r = v }

fn local() -> u8 {
    var n: u8 = 5
    inc(&mut n)
    let r = &n
    read(r) +% read(&n)
}

fn cells() -> u8 {
    var c = Cell { v: 0 }
    set(&mut c, 3)
    let r = &c.v
    var out: u8 = 0
    put(&mut out, r +% 1)
    out
}

fn pick(a: &u8, b: &u8, first: bool) -> u8 {
    var r = a
    if !first { r = b }
    r +% 0
}
