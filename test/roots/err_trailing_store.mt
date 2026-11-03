// mote: check
// A trailing block's local may not escape into a variable outside it.
fn each(xs: &[u8], f: fn(u8)) {}

fn main() -> u8 {
    let xs: [u8; 3] = [1, 2, 3]
    let z: u8 = 0
    var last: &u8 = &z
    each(&xs) { x =>
        let copy: u8 = x
        // error@+1: cannot store a reference to local 'copy' in local 'last', which outlives it
        last = &copy
    }
    last +% 0
}
