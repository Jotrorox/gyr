// mote: check
// A wildcard or a binding covers the rest.
enum Level { Cold, Ok(i16), Hot(i16) }

fn f(l: Level) -> u8 {
    match l {
        Level.Cold => 0,
        _ => 1,
    }
}
fn g(l: Level) -> u8 {
    match l {
        Level.Hot(t) if t > 90 => 2,
        other => 1,
    }
}
