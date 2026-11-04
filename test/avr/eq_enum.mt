// mote: size --sim --target attiny85
// `==` and `!=` on enums with payloads, Option and Result (docs/ir.md §2,
// "Equality of aggregates"): the tags, then the payload of that variant,
// field by field. doc.pdf compares `power.wake_cause() == Some(Cause.X)`
// (docs/exec.md §6). The values come from statics, so nothing folds;
// eq_enum.run.sim expects every check to pass.
struct P { x: u8, y: u16 }
enum Shape { Dot, Line(u8), Box(u8, u16), Pt(P) }
enum Cause { External, Watchdog, Trap(P) }

static var a8: u8 = 7
static var b8: u8 = 9
static var w: u16 = 0x1234

static var checks: u8 = 0
static var fails: u8 = 0

fn check(ok: bool) {
    checks = checks +% 1
    if !ok { fails = fails +% 1 }
}

fn main() {
    let none: Option<u8> = None
    let some7: Option<u8> = Some(a8)
    let some9: Option<u8> = Some(b8)
    check(some7 == Some(7))
    check(some7 != some9)
    check(some7 != none)
    check(none == None)
    check(!(none != None))
    let l7 = Shape.Line(a8)
    let l9 = Shape.Line(b8)
    let bx = Shape.Box(a8, w)
    check(l7 == Shape.Line(7))
    check(l7 != l9)
    check(l7 != Shape.Dot)
    check(Shape.Dot == Shape.Dot)
    check(bx == Shape.Box(7, 0x1234))
    check(bx != Shape.Box(7, 0x1235))
    check(bx != Shape.Box(8, 0x1234))
    check(Shape.Pt(P { x: a8, y: w }) == Shape.Pt(P { x: 7, y: 0x1234 }))
    check(Shape.Pt(P { x: a8, y: w }) != Shape.Pt(P { x: 7, y: 0x1334 }))
    let c: Option<Cause> = Some(Cause.Watchdog)
    check(c == Some(Cause.Watchdog))
    check(c != Some(Cause.External))
    check(c != None)
    let t: Option<Cause> = Some(Cause.Trap(P { x: b8, y: w }))
    check(t == Some(Cause.Trap(P { x: 9, y: 0x1234 })))
    check(t != Some(Cause.Trap(P { x: 9, y: 0x1230 })))
    check(t != c)
    let r: Result<u8, Cause> = Ok(a8)
    check(r == Ok(7))
    check(r != Ok(8))
    check(r != Err(Cause.External))
    let e: Result<u8, Cause> = Err(Cause.Watchdog)
    check(e == Err(Cause.Watchdog))
    check(e != Err(Cause.External))
    check((a8, w) == (7, 0x1234))
    check((a8, w) != (7, 0x1233))
}
