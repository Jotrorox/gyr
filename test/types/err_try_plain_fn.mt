// mote: check
enum E { Bad, Worse }
fn parse(b: u8) -> Result<u8, E> {
    if b > 9 { return Err(E.Bad) }
    Ok(b)
}

fn f(b: u8) -> u8 {
    // error@+1: '?' returns early with the error, but the enclosing function returns u8, not a Result
    parse(b)?
}
