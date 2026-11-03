// mote: check
const TABLE: [u8; 4] in flash = [1, 2, 3, 4]

fn f(xs: &ram [u8]) {}
fn g() {
    // error@+1: expected &ram [u8], found &flash [u8; 4]
    f(&TABLE)
}
