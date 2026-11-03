// mote: check
// A struct holding a truncated reference: reading its other fields is fine,
// reading the reference is not.
struct View { first: &u8, count: u8 }

fn main() -> u8 {
    var s: [u8; >..<] = []
    s.push(1)
    let v = View { first: &s[0], count: 1 }
    s.pop()
    let n = v.count
    // error@+1: 'v' is used after local 's' was truncated on line 10
    let f = v.first
    n
}
