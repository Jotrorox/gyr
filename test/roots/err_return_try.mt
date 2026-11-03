// mote: check
// S2: '?' returns the error, so it may not refer to a local either.
fn check(e: &u8) -> Result<u8, &u8> { Err(e) }

fn run() -> Result<u8, &u8> {
    let code: u8 = 4
    // error@+1: cannot return a reference to local 'code' from 'run': it ends when 'run' returns
    let v = check(&code)?
    Ok(v)
}
