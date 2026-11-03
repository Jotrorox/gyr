// mote: check
// Repeat literals and arrays of arrays.
fn f() -> u16 {
    let z: [u16; 8] = [0; 8]
    let m: [[u8; 2]; 2] = [[1, 2], [3, 4]]
    z[0] + m[1][0] as u16
}
