// mote: check
// "..." is typed by context: a flash slice, or a u8 array that fits.
fn f(path: &[u8]) -> u8 {
    let s: &[u8] = "hi"
    let name: [u8; ..8] = "c6-roof"
    let pair: [u8; 2] = "ok"
    let f: &flash [u8] = "flash"
    match path {
        "/" => 1,
        "/temp" | "/t" => 2,
        _ => 0,
    }
}
