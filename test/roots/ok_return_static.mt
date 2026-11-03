// mote: check --roots
// Statics live for the whole program.
static TABLE: [u8; 4] = [1, 2, 3, 4]

fn entry(i: usize) -> &u8 { &TABLE[i] }

fn main() -> u8 {
    let r = entry(2)
    r +% 0
}
