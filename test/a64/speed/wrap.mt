// mote: build --asm
// Shrink-wrapping (docs/host.md §17, round 2), with opt = "speed": count's
// leaves return before any frame is made (`ret` with no ldp), the prologue
// in the landing before the calls, the values live into it copied to the
// callee-saved registers there; value's number arm returns by itself (the
// ret its arms met at copied into it), its other arms through a landing;
// pick has no call and its checks alone asked for the frame record: it has
// no frame at all, its trap stub out of line after its ret; keep's loop
// stays behind its prologue (no block before the call returns).
use os.stdio

static var ONE: u32 = 1
static var WORDS: [u32; 8] = [5, 0xFFFF_FFFF, 7, 2, 0xFFFF_FFFF, 9, 1, 3]

struct Kid { l: u32, r: u32 }

#[recursive(max_depth = 8)]
fn count(t: &[Kid], n: u32) -> u64 {
    let l = t[n].l
    if l == 0xFFFF_FFFF { return 1 }
    let r = t[n].r
    if r == 0xFFFF_FFFF { return 1 }
    1 + count(t, l) + count(t, r)
}

enum Ex {
    Num { v: i32 },
    Add { l: u32, r: u32 },
    Neg { of: u32 },
}

#[recursive(max_depth = 8)]
fn value(t: &[Ex], e: u32, p: i64) -> i64 {
    match &t[e] {
        Ex.Num { v } => (v as i64 + p) % 1000003,
        Ex.Add { l, r } => (value(t, l, p) + value(t, r, p)) % 1000003,
        Ex.Neg { of } => (1000003 - value(t, of, p)) % 1000003,
    }
}

fn pick(s: &[u32], i: usize) -> u32 {
    var t: u32 = 1
    for k in 0..i { t = t *% 3 +% s[k * 2] }
    t
}

fn keep(s: &[u32]) -> u32 {
    var t: u32 = pick(s, 0)
    for i in 0..s.len() { t = t +% s[i] }
    t
}

fn main() {
    let t: [Kid; 3] = [Kid { l: 1, r: 2 }, Kid { l: 0xFFFF_FFFF, r: 0 }, Kid { l: 0xFFFF_FFFF, r: 0 }]
    let x: [Ex; 3] = [Ex.Add { l: 1, r: 2 }, Ex.Num { v: 40 }, Ex.Neg { of: 1 }]
    let k = ONE as usize
    if count(&t, 0) + value(&x, 0, 3) as u64 + pick(&WORDS, k) as u64 + pick(&WORDS, k + 1) as u64 + keep(&WORDS) as u64 + keep(&WORDS[2..]) as u64 == 9 {
        stdio.out("nine\n")
    }
}
