// mote: timing total.poll
// A flash constant read through a reference by an async function
// (docs/passes.md §3, docs/stack.md §10.2): on a part that reads flash
// with RAM's loads, `total`'s instances for TABLE in flash and RAMTAB in
// RAM merge, the survivor marked as given flash, and so is its poll:
// `total.poll` counts the lines of every flash constant, TABLE's among
// them (its xip line says "and the flash constants it reads", which with
// RAMTAB in both calls it does not).
use hal.timer

const TABLE: [u16; 8] = [10, 200, 3000, 4000, 5, 6, 7, 8]
static var RAMTAB: [u16; 8] = [1, 2, 3, 4, 5, 6, 7, 8]
static var out: u32 = 0

async fn total(s: &[u16; 8]) -> u32 {
    var t: u32 = 0
    for v in s { t = t +% v as u32 }
    await timer.after(1.ms())
    t
}

async fn main() {
    out = await total(&TABLE)
    out = out +% await total(&RAMTAB)
}
