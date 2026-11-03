// mote: check
// Nested payloads: every Ok(Some/None) and Err covered.
enum E { Bad, Worse }

fn f(r: Result<Option<u8>, E>) -> u8 {
    match r {
        Ok(Some(v)) => v,
        Ok(None) => 0,
        Err(E.Bad) => 1,
        Err(E.Worse) => 2,
    }
}
