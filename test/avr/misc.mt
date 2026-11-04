// mote: size --sim --target attiny85
// What the other programs leave out (docs/avr.md §6): unit conversions of
// run-time values (intrinsic unit: widening and a multiply by the unit's
// scale), a frame of more than 63 bytes in a function that is not main
// (its prologue moves Y with subi/sbci), statics initialised with enums,
// Options and structs, shifts by a run-time amount of 0, and loops whose
// trip counts the backend records. misc.run.sim expects every check to
// pass. long() has a branch over more than 64 words: the branch becomes
// the opposite branch over an rjmp (docs/avr.md §6.1, avr_out.c relax).
enum Mode { Off = 0, Slow = 3, Fast = 0x20 }
struct Cfg { mode: Mode, rate: Option<u16>, scale: i8 }

static var ms: u16 = 1500
static var us: u8 = 250
static var mhz: u8 = 8
static var zero: u8 = 0
static var cfg: Cfg = Cfg { mode: Mode.Fast, rate: Some(9600), scale: -3 }

static var checks: u8 = 0
static var fails: u8 = 0

fn check(ok: bool) {
    checks = checks +% 1
    if !ok { fails = fails +% 1 }
}

fn spread(seed: u8) -> u16 {
    var buf: [u8; 80] = [0; 80]
    for i in 0..80 { buf[i] = seed +% i as u8 }
    var s: u16 = 0
    for i in 0..80 { s = s +% buf[i] as u16 }
    s
}

static var wide: u32 = 0x10203

fn long(n: u8) -> u32 {
    var t: u32 = wide
    if n > 3 {
        t = t +% (t >> 3) +% 1
        t = t +% (t >> 3) +% 2
        t = t +% (t >> 3) +% 3
        t = t +% (t >> 3) +% 4
        t = t +% (t >> 3) +% 5
        t = t +% (t >> 3) +% 6
        t = t +% (t >> 3) +% 7
        t = t +% (t >> 3) +% 8
        t = t +% (t >> 3) +% 9
        t = t +% (t >> 3) +% 10
        t = t +% (t >> 3) +% 11
        t = t +% (t >> 3) +% 12
        t = t +% (t >> 3) +% 13
        t = t +% (t >> 3) +% 14
        t = t +% (t >> 3) +% 15
        t = t +% (t >> 3) +% 16
        t = t +% (t >> 3) +% 17
        t = t +% (t >> 3) +% 18
        t = t +% (t >> 3) +% 19
        t = t +% (t >> 3) +% 20
        t = t +% (t >> 3) +% 21
        t = t +% (t >> 3) +% 22
        t = t +% (t >> 3) +% 23
        t = t +% (t >> 3) +% 24
    }
    t
}

fn main() {
    let d = ms.ms()
    check(d == 1500.ms())
    let e = us.us()
    check(e == 250.us())
    let f = mhz.mhz()
    check(f == 8.mhz())
    check(spread(5) == 3560)
    check(cfg.mode as u8 == 0x20)
    check(cfg.rate.unwrap_or(0) == 9600)
    check(cfg.scale == -3)
    check(ms << zero == 1500 && us >> zero == 250)
    check(ms >> (zero +% 4) == 93)
    check(long(2) == 0x10203)
    check(long(9) == 1116580)
}
