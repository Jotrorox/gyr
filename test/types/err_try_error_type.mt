// mote: check
enum E { Bad, Worse }
fn parse(b: u8) -> Result<u8, E> {
    if b > 9 { return Err(E.Bad) }
    Ok(b)
}

enum Other { Nope }
fn g() -> Result<u8, Other> {
    // error@+1: '?' would return the error E, but the function returns Result<u8, Other>
    let v = parse(1)?
    Ok(v)
}
