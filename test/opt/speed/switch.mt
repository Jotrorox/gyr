// mote: ir --verify --after speed
// A chain of equality tests of one byte (docs/host.md §17, pass_switch)
// is a binary search on `lt` of its constants, leaves of at most three
// tests; where nothing matched, the chain's end. The `||` of the first
// test, after jump threading, is part of the chain; a test the edge into
// a block decides branches once (pass_known).
static var TEXT: [u8; 8] = [123, 34, 58, 44, 32, 125, 120, 93]

fn kind(b: u8) -> u32 {
    if b == 32 || b == 10 || b == 13 || b == 9 {
        0
    } else if b == 123 {
        1
    } else if b == 125 {
        2
    } else if b == 91 {
        3
    } else if b == 93 {
        4
    } else if b == 58 {
        5
    } else if b == 44 {
        6
    } else if b == 34 {
        7
    } else {
        8
    }
}

fn main() -> u8 {
    var t: u32 = 0
    for i in 0..8 { t +%= kind(TEXT[i]) * (i as u32 + 1) }
    t as u8
}
