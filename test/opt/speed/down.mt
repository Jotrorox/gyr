// mote: size --checks
// A count down from a length (docs/passes.md §5, round 4): `i` starts
// equal to the length of tmp, is below it after `i -= 1` behind `i > 0`
// (at most a length, less 1, not below 0), so at the loop's head, where
// the two meet, it is at most the length, and `tmp[i]` keeps no check;
// `j` counts down from one more than the length, and its check stays.
static var N: u32 = 7

fn main() -> u8 {
    var tmp: [u8; ..24] = []
    for k in 0..N { tmp.push(k as u8).unwrap() }
    var s: u8 = 0
    var i = tmp.len()
    while i > 0 {
        i -= 1
        s +%= tmp[i]
    }
    var j = tmp.len() + 1
    while j > 0 {
        j -= 1
        s +%= tmp[j]
    }
    s
}
