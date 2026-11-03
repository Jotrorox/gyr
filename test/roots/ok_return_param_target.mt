// mote: check --roots
// S2: what a parameter points to belongs to the caller.
struct Pair { a: u8, b: u8 }

fn second(p: &Pair) -> &u8 { &p.b }

fn main() -> u8 {
    let p = Pair { a: 1, b: 2 }
    let r = second(&p)
    r +% 0
}
