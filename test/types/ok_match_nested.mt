// mote: check
// Exhaustiveness looks into payloads.
enum E { Bad }
fn f(r: Result<Option<u8>, E>) -> u8 {
    match r {
        Ok(Some(v)) => v,
        Ok(None) => 0,
        Err(_) => 1,
    }
}
fn g(o: Option<bool>) -> u8 {
    match o {
        Some(true) => 2,
        Some(false) => 1,
        None => 0,
    }
}
