// mote: check
// S1: storing into a field is a store into the struct's root.
struct Holder { r: &u8, n: u8 }

fn main() -> u8 {
    let x: u8 = 1
    var h = Holder { r: &x, n: 0 }
    {
        let y: u8 = 2
        // error@+1: cannot store a reference to local 'y' in local 'h', which outlives it
        h.r = &y
    }
    h.n
}
