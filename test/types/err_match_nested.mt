// mote: check
enum E { Bad }
fn f(r: Result<Option<u8>, E>) -> u8 {
    // error@+1: match on Result<Option<u8>, E> does not cover Ok(None)
    match r {
        Ok(Some(v)) => v,
        Err(_) => 1,
    }
}
