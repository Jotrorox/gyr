// mote: check
// undefined leaves a typed buffer uninitialised.
static var buf: [u8; 64] = undefined
fn f() -> u8 {
    var scratch: [u8; 16] = undefined
    scratch[0] = 1
    scratch[0]
}
