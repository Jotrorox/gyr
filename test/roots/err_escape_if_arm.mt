// mote: check
// S3 for if arms.
fn main(c: bool) -> u8 {
    let x: u8 = 1
    let r = if c {
        let t: u8 = 2
        // error@+1: this branch's value refers to local 't', which ends with the branch
        &t
    } else {
        &x
    }
    r +% 0
}
