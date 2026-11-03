// mote: check
fn f() {
    // error@+1: 'in flash' places statics and constants; a local lives on the stack
    let x: u8 in flash = 1
}
