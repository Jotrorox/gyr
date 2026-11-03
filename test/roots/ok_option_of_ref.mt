// mote: check
// Option and if let carry roots through.
fn find(xs: &[u8], v: u8) -> ?&u8 {
    var i: usize = 0
    while i < xs.len() {
        if xs[i] == v { return Some(&xs[i]) }
        i += 1
    }
    None
}

fn main() -> u8 {
    let xs: [u8; 3] = [1, 2, 3]
    if let Some(r) = find(&xs, 2) {
        return r +% 0
    }
    0
}
