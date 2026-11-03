// mote: check
// [] is the empty value of any array type.
fn f() {
    let a: [u8; ..4] = []
    var g: [u16; >..] = []
    var s: [u8; >..<] = []
    let z: [u8; 0] = []
    let r: &[u8] = &[]
}
