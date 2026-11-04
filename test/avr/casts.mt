// mote: size --sim --target attiny85
// `as` and .try_into() (docs/avr.md §6.1, §6.7): widening fills with
// zeros or the sign, narrowing keeps the low bytes, the byte-order types
// are their bytes reversed, bool widens; try_into tests the target's
// bounds. casts.run.sim expects every check to pass.
static var m8: i8 = -2
static var p8: u8 = 0xF0
static var m16: i16 = -300
static var u: u32 = 0x89ABCDEF
static var m64: i64 = -5
static var t: bool = true
static var w: u16 = 0x1234

static var checks: u8 = 0
static var fails: u8 = 0

fn check(ok: bool) {
    checks = checks +% 1
    if !ok { fails = fails +% 1 }
}

fn main() {
    check(m8 as i16 == -2)
    check(m8 as u16 == 0xFFFE)
    check(m8 as i64 == -2)
    check(m8 as u32 == 0xFFFFFFFE)
    check(p8 as i16 == 240)
    check(p8 as i8 == -16)
    check(m16 as i8 == -44)
    check(m16 as u8 == 212)
    check(m16 as i32 == -300)
    check(u as u8 == 0xEF)
    check(u as u16 == 0xCDEF)
    check(u as i16 == -12817)
    check(u as u64 == 0x89ABCDEF)
    check(u as i64 == 2309737967)
    check(m64 as i8 == -5)
    check(m64 as u32 == 0xFFFFFFFB)
    check(t as u8 == 1)
    check(t as u32 == 1)
    let be = w as u16be
    check(be as u16 == 0x1234)
    check((be as u16) >> 8 == 0x12)
    let a: Option<u8> = m16.try_into()
    check(a.is_none())
    let b: Option<i8> = p8.try_into()
    check(b.is_none())
    let c: Option<u8> = (m16 + 400).try_into()
    check(c.unwrap_or(0) == 100)
    let d: Option<i8> = m8.try_into()
    check(d.unwrap_or(0) == -2)
    let e: Option<u16> = u.try_into()
    check(e.is_none())
    let f: Option<i16> = m64.try_into()
    check(f.unwrap_or(0) == -5)
    let g: Option<u8> = m64.try_into()
    check(g.is_none())
}
