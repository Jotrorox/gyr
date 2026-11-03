// mote: check
// ? propagates the error of a Result into a Result-returning function.
enum E { Bad, Worse }
fn parse(b: u8) -> Result<u8, E> {
    if b > 9 { return Err(E.Bad) }
    Ok(b)
}

fn twice(b: u8) -> Result<u8, E> {
    let v = parse(b)?
    Ok(v +% parse(v)?)
}
async fn later(b: u8) -> Result<(), E> {
    parse(b)?
    Ok(())
}
