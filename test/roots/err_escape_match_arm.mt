// mote: check
// A match arm's bindings end with the arm.
fn main(o: Option<u8>) -> u8 {
    let x: u8 = 0
    let r = match o {
        // error@+1: this branch's value refers to local 'v', which ends with the branch
        Some(v) => &v,
        None => &x,
    }
    r +% 0
}
