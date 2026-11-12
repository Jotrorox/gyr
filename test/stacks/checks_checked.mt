// mote: size --checks
// checks_proven.mt with a while loop: the count of 'xs' is not known, so
// its stack is checked and each push compares the top with the stack's
// limit (a data-stack check, listed here and by --traps); 'ys' is bounded
// by max = 12 instead, so its push compares its length with 12.
fn main() {
    var xs: [u8; >..] = []
    var i: u8 = 0
    while i < 12 {
        xs.push(i *% 3)
        i += 1
    }
    var ys: [u8; >..] = [] max = 12
    for x in xs {
        if x > 10 { ys.push(x) }
    }
    assert(ys.len() == 8)
}
