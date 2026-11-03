// mote: check
// The Option and Result methods core provides.
enum E { Bad, Worse }

fn f(o: Option<u8>) -> u8 { if o.is_some() { o.unwrap_or(0) } else { 0 } }
fn g(o: Option<u8>) -> Result<u8, E> { o.ok_or(E.Bad) }
fn h(r: Result<u8, E>) -> Option<u8> { if r.is_err() { None } else { r.ok() } }
