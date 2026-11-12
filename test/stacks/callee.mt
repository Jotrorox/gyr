// mote: size --stacks
// A callee's array on top of its caller's (docs/stacks.md §3.2): 'digits'
// is declared while main's 'out' is live, but out is not pushed while
// digits exists, so both share one stack. The stack's high-water mark is
// main's array plus the deepest call's.
fn digit_sum(n: u16) -> u8 {
    var digits: [u8; >..] = []
    var v = n
    for _ in 0..5 {
        digits.push((v % 10) as u8)
        v = v / 10
    }
    var s: u8 = 0
    for d in digits { s +%= d }
    s
}

fn main() {
    var out: [u8; >..] = []
    for k in 0..3 {
        let s = digit_sum(1234 + k)
        out.push(s)
    }
    assert(out[0] == 10)
    assert(out[2] == 12)
}
