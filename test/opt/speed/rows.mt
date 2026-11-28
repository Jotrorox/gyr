// mote: ir --verify --after speed
// A 2D stencil's copy (docs/host.md §17, pass_version): its elements at
// y * w + x plus a constant come in rows, each a slice made before the
// copy from the row's registers and its smallest constant; each element
// is then at the counter plus a small constant of its row's slice, which
// a load folds (one add for x - 1 and one for x + 1 for every row).
// A loop that reads a static it also stores keeps the value in a register
// across iterations (pass_promote), the stores staying; a copy of the
// loop's pointer that the arms read is the pointer itself
// (pass_coalesce), and the tag the arms read where they meet is the one
// the test read (pass_avail).
static var POS: usize = 0
static var W: u32 = 4

fn rows(src: &[u8; >..], dst: &mut [u16; >..], w: u32) {
    for y in 1..w - 1 {
        for x in 1..w - 1 {
            let i = y * w + x
            dst[i] = src[i - w] as u16 + src[i - 1] as u16 + src[i + 1] as u16 + src[i + w] as u16
        }
    }
}

fn skip(text: &[u8; >..]) {
    while POS < text.len() && text[POS] == 32 { POS += 1 }
}

enum E {
    A,
    B { v: u8 },
}

fn count(es: &[E; >..]) -> u32 {
    var n: u32 = 0
    for e in es {
        n +%= match e {
            E.A => 1,
            E.B { v } => v as u32,
        }
    }
    n
}

fn main() -> u8 {
    var a: [u8; >..] = []
    var b: [u16; >..] = []
    var es: [E; >..] = []
    for i in 0..16 {
        a.push(32)
        b.push(0)
        es.push(E.B { v: i as u8 })
    }
    rows(&a, &mut b, W)
    skip(&a)
    (b[5] as u32 + POS as u32 + count(&es)) as u8
}
