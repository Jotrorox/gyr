// mote: check
fn f(s: &ram [u8]) {}
fn g() {
    // error@+1: expected &ram [u8], found &flash [u8]; memory spaces do not convert
    f("text")
}
