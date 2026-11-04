// mote: build --sim --target attiny85 --asm
// A checked add or subtract of a constant is decided by the operation's
// own flags (docs/avr.md §6.4): the operation first, then a branch over
// the trap call. An add of a constant is `subi`/`sbci` of the negated
// constant, after which a carry means no overflow (`brcs`); a subtract
// traps on a borrow (`brcc`); a signed one reads V (`brvc`); a pair with
// `adiw` traps on its carry. An unsigned add of 1 is `inc`, which leaves
// the carry alone, and a signed add of -128 overflows differently from
// the subtract of its negation: both keep the separate check.
// check_fuse.run.sim runs every one without overflow and counts them.
static var u: u8 = 200
static var s: i8 = 20
static var w: u16 = 60000
static var p: u16 = 1000
static var m: i8 = 100

static var checks: u8 = 0
static var fails: u8 = 0

fn check(ok: bool) {
    checks = checks +% 1
    if !ok { fails = fails +% 1 }
}

fn main() {
    var a = u
    a = a + 50
    check(a == 250)
    var b = u
    b = b - 7
    check(b == 193)
    var c = s
    c = c + 100
    check(c == 120)
    var d = s
    d = d - 100
    check(d == -80)
    var e = w
    e = e + 5000
    check(e == 65000)
    var f = p
    f = f + 40
    check(f == 1040)
    var g = u
    g = g + 1
    check(g == 201)
    var h = m
    h = h + (-128)
    check(h == -28)
}
