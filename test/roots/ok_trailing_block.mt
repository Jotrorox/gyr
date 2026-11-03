// mote: check
// A trailing block runs inside the call; its parameters and locals are its own.
fn apply(xs: &[u8], f: fn(u8) -> u8) -> u8 { 0 }

fn main() -> u8 {
    let xs: [u8; 3] = [1, 2, 3]
    let k: u8 = 2
    apply(&xs) { x =>
        let r = &k
        x +% r
    }
}
