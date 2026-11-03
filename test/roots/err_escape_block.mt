// mote: check
// S3: a block's value may not refer to what the block declares.
fn main() -> u8 {
    let r = {
        let t: u8 = 5
        // error@+1: this block's value refers to local 't', which ends with the block
        &t
    }
    r +% 0
}
