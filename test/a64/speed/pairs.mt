// mote: build --asm
// Pairs of accesses (docs/host.md §17, round 2), with opt = "speed": the
// probe reads a slot's key and node, four bytes apart, with one ldp; the
// push stores the node's two links with one stp; swap's loads are in the
// other order (the higher first): one ldp still, its registers swapped.
use os.stdio

static var MASK: u64 = 15
static var CELLS: [u64; 4] = [1, 2, 3, 4]

struct Slot { key: i32, node: u32 }

struct Link { l: u32, r: u32 }

fn probe(slots: &[Slot], key: i32) -> u64 {
    var i = (key as u64) & MASK
    loop {
        let s = slots[i]
        if s.node == 0xFFFF_FFFF || s.key == key { break }
        i = (i + 1) & MASK
    }
    i
}

fn link(pool: &mut [Link; >..], l: u32, r: u32) -> u32 {
    pool.push(Link { l: l, r: r })
    (pool.len() - 1) as u32
}

fn swap(c: &[u64; 4]) -> u64 { c[3] * 3 + c[2] }

fn main() {
    var slots: [Slot; 16] = [Slot { key: 0, node: 0xFFFF_FFFF }; 16]
    slots[3] = Slot { key: 3, node: 1 }
    var pool: [Link; >..] = []
    let a = link(&mut pool, 0xFFFF_FFFF, 0xFFFF_FFFF)
    let b = link(&mut pool, a, a)
    if probe(&slots, 3) + b as u64 + swap(&CELLS) == 7 { stdio.out("seven\n") }
}
