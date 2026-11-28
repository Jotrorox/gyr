// mote: build --asm
// Round 3 of task 87's x86-64 work (docs/x64.md §4, §5), on Linux on x86-64
// with opt = "speed": in `probe` the u64 index cast to a usize is the
// index's own register, no move into one of its own; in `fnv` the xor and
// the multiply work in the hash's register (a write after the value's
// last read starts a segment of its own, so the xor's result takes the
// hash's register: `xor h, b; imul h, p`, no move); in `tally` and `walk`
// the statics a loop loads and stores (the sum, the data stack's top at
// every push of the queue the loop reads) are addressed rip-relative,
// their addresses in no register; in `calls` the eight sums live across a
// call leave some spilled, and a compare of a spilled one against a
// constant reads its slot (`cmp [rsp + d], imm`) with no reload first.
use hal.host.{exit}

struct Slot { key: u32, node: u32 }

fn probe(slots: &[Slot], key: u32, mask: u64) -> u64 {
    var i: u64 = (key as u64 *% 0x9E3779B97F4A7C15) >> 24 & mask
    loop {
        let s = slots[i as usize]
        if s.node == 0xFFFFFFFF || s.key == key { break }
        i = (i + 1) & mask
    }
    i
}

fn fnv(s: &[u8]) -> u64 {
    var h: u64 = 14695981039346656037
    for b in s { h = (h ^ b as u64) *% 1099511628211 }
    h
}

static var total: u64 = 0

fn tally(a: &[u32]) {
    for v in a {
        total = total +% v as u64
    }
}

fn walk(a: &[u32], seen: &mut [u8; 64]) -> u32 {
    var q: [u32; >..] = []
    q.push(a[0] & 63)
    var h: usize = 0
    var s: u32 = 0
    while h < q.len() {
        let u = q[h]
        h += 1
        s ^= u
        for k in 1..4 {
            let w = (u *% 7 +% k) & 63
            if seen[w] == 0 {
                seen[w] = 1
                q.push(w)
            }
        }
    }
    s
}

#[recursive(max_depth = 64)]
fn depth(v: u64) -> u64 {
    if v < 2 { return v }
    1 + depth(v >> 1)
}

fn calls(a: &[u64], lim: u64) -> u64 {
    var c0: u64 = 0
    var c1: u64 = 1
    var c2: u64 = 2
    var c3: u64 = 3
    var c4: u64 = 4
    var c5: u64 = 5
    var c6: u64 = 6
    var c7: u64 = 7
    var n: u64 = 0
    for v in a {
        let d = depth(v)
        c0 = c0 +% d
        c1 = c1 ^ d
        c2 = c2 +% (d << 1)
        c3 = c3 ^ (d << 2)
        c4 = c4 +% (d << 3)
        c5 = c5 ^ (d << 4)
        c6 = c6 +% (d << 5)
        c7 = c7 ^ (d << 6)
        if c0 > lim { n +%= 1 }
        if c1 > lim { n +%= 2 }
        if c2 > lim { n +%= 3 }
        if c3 > lim { n +%= 4 }
        if c4 < 4000 { n +%= 5 }
        if c5 < 4000 { n +%= 6 }
        if c6 < 4000 { n +%= 7 }
        if c7 < 4000 { n +%= 8 }
    }
    c0 ^ c1 ^ c2 ^ c3 ^ c4 ^ c5 ^ c6 ^ c7 ^ n
}

fn main() {
    var slots: [Slot; 64] = [Slot { key: 0, node: 0xFFFFFFFF }; 64]
    var bytes: [u8; 64] = [0; 64]
    var words: [u32; 64] = [0; 64]
    var wide: [u64; 64] = [0; 64]
    var x: u64 = 88172645463325252
    for i in 0..48 {
        x ^= x << 13
        x ^= x >> 7
        x ^= x << 17
        slots[i] = Slot { key: x as u32, node: i as u32 }
        bytes[i] = x as u8
        words[i] = (x >> 8) as u32
        wide[i] = x >> 3
    }
    tally(&words)
    let r = probe(&slots, words[5], 63) +% fnv(&bytes) +% total +% calls(&wide, 1000) +% walk(&words, &mut bytes) as u64
    exit((r & 0x3F) as i32)
}
