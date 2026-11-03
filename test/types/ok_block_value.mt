// mote: check
// A block's last expression is its value.
fn f() -> u8 {
    let x = {
        let y: u8 = 1
        y + 1
    }
    x
}
