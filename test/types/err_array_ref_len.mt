// mote: check
fn eight(x: &[u8; 8]) {}
fn f() {
    let a: [u8; 4] = [1, 2, 3, 4]
    // error@+1: expected &[u8; 8], found &ram [u8; 4]
    eight(&a)
}
