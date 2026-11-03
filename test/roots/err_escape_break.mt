// mote: check
// S3 for break values.
fn main() -> u8 {
    let r = loop {
        let t: u8 = 3
        // error@+1: this break value refers to local 't', which ends with the loop body
        break &t
    }
    r +% 0
}
