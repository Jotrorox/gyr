// mote: timing --sim
// A flash constant read through a reference (docs/stack.md §10.2): the
// instance `total[flash]` may read any flash constant, so its bound counts
// the lines of all of them, and `sum_ram`, in SRAM, calls it and is only
// bounded, saying why. flashref.run.sim checks the bound in the simulator
// with the cache on: the first call of `total` takes TABLE's misses.
const TABLE: [u16; 8] = [10, 200, 3000, 4000, 5, 6, 7, 8]
static var out: u32 = 0

fn total(s: &[u16; 8]) -> u32 {
    var t: u32 = 0
    for v in s { t = t +% v as u32 }
    t
}

#[ram]
fn sum_ram() -> u32 { total(&TABLE) }

fn main() {
    out = sum_ram()
}
