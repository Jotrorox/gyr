// mote: timing --sim
// test/thumb/stack/timing.mt on the full test part (docs/stack.md §12):
// Hazard3's cycles from the simulator's table, as from SRAM. A forward
// branch costs 1 not taken and 2 taken, a backward one 1..2 either way
// (the predictor), a return 2..3 (its target's alignment), so every
// function that returns is data-dependent within a range here; a loop
// with a trip count computed at run time is unbounded, and so is its
// caller. timing.run.sim runs it with --profile: every count is inside.
static var x: u32 = 5
static var y: u32 = 9
static var out: u32 = 0
static var table: [u8; 6] = [1, 2, 3, 4, 5, 6]

fn straight(a: u32, b: u32) -> u32 { (a +% b) ^ 0x5A }

fn counted() -> u32 {
    var s: u32 = 0
    var i: u32 = 0
    while i < 10 {
        s = s +% i
        i = i +% 1
    }
    s
}

fn summed() -> u32 {
    var s: u32 = 0
    for v in table { s = s +% v as u32 }
    s
}

fn pick(a: u32) -> u32 {
    if a > 3 { (a +% 7) ^ (a >> 1) } else { a }
}

fn spin(n: u32) -> u32 {
    var s: u32 = 0
    var i: u32 = 0
    while i < n {
        s = s +% 3
        i = i +% 1
    }
    s
}

fn twice(n: u32) -> u32 { spin(n) +% spin(1) }

fn main() {
    var r = straight(x, y)
    r = r +% counted() +% summed()
    r = r +% pick(x) +% pick(1) +% twice(y)
    out = r
}
