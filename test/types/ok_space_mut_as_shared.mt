// mote: check
// A &mut is also a &.
fn read(x: &u8) -> u8 { x }
fn f() -> u8 {
    var v: u8 = 3
    read(&mut v)
}
