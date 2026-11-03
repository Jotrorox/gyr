// mote: check
// error@+1: function 'f' returns u8 but its body ends without a value
fn f() -> u8 {
    let x: u8 = 1
}
