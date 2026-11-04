// mote: ir -v --after checkfree
// A #[checkfree] kernel whose checks are all proven compiles: the index
// is masked into range, the loop is bounded, the sum wraps. A generic
// one is checked per instance (here mix<u8>), and a function a kernel
// calls is not part of the kernel (helper keeps its check).
fn helper(a: u8, b: u8) -> u8 { a + b }

#[checkfree]
fn kernel(buf: &[u8; 16], seed: u8) -> u8 {
    var s: u8 = seed
    for k in 0..16 {
        s = s +% buf[(s as usize +% k) & 15]
    }
    helper(s, 1)
}

#[checkfree]
fn mix<T: Int>(a: T, b: T) -> T { (a ^ b) +% a }

fn main() -> never {
    let buf: [u8; 16] = [0; 16]
    let r = kernel(&buf, 3)
    let m = mix(r, 5)
    loop {}
}
