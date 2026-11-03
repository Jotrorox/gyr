// mote: check
// Result<(), E> with Ok(()) and early errors.
enum E { Nack, Crc }
fn check(ack: bool, crc: u8) -> Result<(), E> {
    if !ack { return Err(E.Nack) }
    if crc != 0 { return Err(E.Crc) }
    Ok(())
}
fn both() -> Result<(), E> {
    check(true, 0)?
    check(true, 1)
}
