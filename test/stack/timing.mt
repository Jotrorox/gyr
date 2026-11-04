// mote: timing --sim --target attiny85
// mote timing (docs/stack.md §4): straight-line code and counted loops are
// exact; a branch whose two sides cost differently, a bit test (a skip)
// and a multiply are data-dependent, with the best and the worst case; a
// loop whose trip count is computed at run time is unbounded, and so is
// a function that calls one. The inputs come from statics, so nothing is
// folded at compile time. timing.run.sim runs main and compares: every
// exact function took exactly these cycles in the simulator.
static var x: u8 = 5
static var y: u8 = 9
static var out: u16 = 0
static var table: [u8; 6] = [1, 2, 3, 4, 5, 6]

fn straight(a: u8, b: u8) -> u8 { (a +% b) ^ 0x5A }

fn counted() -> u16 {
    var s: u16 = 0
    var i: u8 = 0
    while i < 10 {
        s = s +% i as u16
        i = i +% 1
    }
    s
}

fn nested() -> u16 {
    var s: u16 = 0
    for i in 0..4 {
        for j in 0..3 { s = s +% (i +% j) as u16 }
    }
    s
}

fn summed() -> u16 {
    var s: u16 = 0
    for v in table { s = s +% v as u16 }
    s
}

fn pick(a: u8) -> u8 {
    if a > 3 { (a +% 7) ^ (a >> 1) } else { a }
}

fn bit(a: u8) -> u8 {
    if a & 4 != 0 { 1 } else { 2 }
}

fn times(a: u16, b: u16) -> u16 { a *% b }

fn spin(n: u8) -> u8 {
    var s: u8 = 0
    var i: u8 = 0
    while i < n {
        s = s +% 3
        i = i +% 1
    }
    s
}

fn twice(n: u8) -> u8 { spin(n) +% spin(1) }

fn main() {
    var r = straight(x, y) as u16
    r = r +% counted() +% nested() +% summed()
    r = r +% pick(x) as u16 +% pick(1) as u16 +% bit(x) as u16 +% bit(y) as u16
    r = r +% times(x as u16, y as u16) +% twice(y) as u16
    out = r
}
