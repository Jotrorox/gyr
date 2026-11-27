// mote: ir --verify --after speed
// Values the passes keep in registers (docs/host.md §17): u8 sums that
// cannot wrap computed in 32 bits, a multiplication by 2 a shift
// (pass_widen, pass_pow2: weigh); a static the loop only reads loaded
// before it (LICM: scaled); an enum's tag read again in the block after
// its test, and a field read after a store in the block before
// (pass_memfwd across an edge: total and bounce).
static var SCALE: u32 = 3

enum Op {
    Lit { v: u8 },
    Add { a: u8, b: u8 },
}

struct V { x: u32, y: u32 }

fn weigh(p: &[u8; >..], i: usize) -> u16 {
    (p[i] as u16 + p[i + 1] as u16 * 2 + p[i + 2] as u16 * 2 + p[i + 3] as u16) >> 2
}

fn scaled(n: u32) -> u32 {
    var s: u32 = 0
    for i in 0..n { s +%= i *% SCALE }
    s
}

fn total(os: &[Op; >..]) -> u32 {
    var t: u32 = 0
    for i in 0..os.len() {
        t +%= match os[i] {
            Op.Lit { v } => v as u32,
            Op.Add { a, b } => a as u32 + b as u32,
        }
    }
    t
}

fn bounce(vs: &mut [V; >..]) -> u32 {
    var n: u32 = 0
    for i in 0..vs.len() {
        let v = &mut vs[i]
        v.y = v.y +% 7
        if v.y > 100 {
            v.y = v.y - 100
            n +%= 1
        }
    }
    n
}

fn main() -> u8 {
    var p: [u8; >..] = []
    var os: [Op; >..] = []
    var vs: [V; >..] = []
    for i in 0..SCALE {
        p.push(i as u8)
        os.push(Op.Add { a: i as u8, b: 1 })
        vs.push(V { x: i, y: i })
    }
    p.push(9)
    p.push(9)
    p.push(9)
    (weigh(&p, SCALE as usize - 1) as u32 + scaled(SCALE) + total(&os) + bounce(&mut vs)) as u8
}
