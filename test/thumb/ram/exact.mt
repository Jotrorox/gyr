// mote: timing --sim
// #[ram] and mote timing on the RP2040 (docs/stack.md §10.2): `checksum`
// and `fold` run from SRAM, with everything they call, so their cycles are
// exact (counted loops, a call of another #[ram] fn); `share` divides,
// through the division helper's copy in SRAM: data-dependent, no miss.
// `plain` runs from XIP flash: bounded, its worst case and the misses of
// its lines; `mixed` is in SRAM but calls `plain`, and `lookup` reads a
// flash constant, so both are bounded too, and say why. exact.run.sim
// measures every one of them in the simulator with the cache on.
static var x: u32 = 5
static var d: u32 = 7
static var out: u32 = 0
const TABLE: [u8; 4] = [3, 1, 4, 1]

#[ram]
fn fold(a: u32, b: u32) -> u32 { ((a << 3) ^ (b >> 1)) +% 0x9E37 }

#[ram]
fn checksum(seed: u32) -> u32 {
    var s: u32 = seed
    var i: u32 = 0
    while i < 8 {
        s = fold(s, i)
        i = i +% 1
    }
    s
}

#[ram]
fn share(a: u32) -> u32 { a / d }

fn plain(a: u32) -> u32 {
    var s: u32 = 0
    var i: u32 = 0
    while i < 4 {
        s = s +% (a ^ i)
        i = i +% 1
    }
    s
}

#[ram]
fn mixed(a: u32) -> u32 { plain(a) +% 1 }

#[ram]
fn lookup(i: u32) -> u32 { TABLE[i & 3] as u32 }

fn main() {
    out = checksum(x) +% share(x) +% mixed(x) +% lookup(x)
}
