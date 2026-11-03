// mote: check
fn configure(mode: u8) -> u8 { mode }
fn f() -> u8 {
    // error@+1: configure has no parameter 'speed'
    configure(speed = 1)
}
