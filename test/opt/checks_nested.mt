// mote: size --checks --target rp2040
// An outer loop's counter keeps its range in an inner loop (docs/passes.md
// §5): a loop head widens only what its back edges bring beyond what its
// forward edges do, so y, which the inner loop does not change, stays
// 1..=62 there and y * 64 + x is proven, as in one loop. It was widened to
// u32's range at the inner head (Phase 4 task 71's blur kept every check of
// its kernel). The counter the inner loop does change still widens, so a
// while loop that only counts up still terminates (count).
fn one(src: &[u8; 4096]) -> u32 {
    var t: u32 = 0
    for y in 1..63 as u32 { t +%= src[y * 64] as u32 }
    t
}

fn two(src: &[u8; 4096]) -> u32 {
    var t: u32 = 0
    for y in 1..63 as u32 {
        for x in 1..63 as u32 { t +%= src[y * 64 + x] as u32 }
    }
    t
}

fn count(src: &[u8; 4096]) -> u32 {
    var t: u32 = 0
    var i: u32 = 0
    for y in 0..4 as u32 {
        while src[i] != 0 { i += 1 }
        t += y
    }
    t + i
}

fn main() -> u8 {
    var b: [u8; 4096] = [1; 4096]
    (one(&b) +% two(&b) +% count(&b)) as u8
}
