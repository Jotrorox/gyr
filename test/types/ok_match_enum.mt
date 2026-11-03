// mote: check
// Every variant listed.
enum Level { Cold, Ok(i16), Hot(i16) }

fn f(l: Level) -> i16 {
    match l {
        Level.Cold => 0,
        Level.Ok(c) => c,
        Level.Hot(c) => c + 1,
    }
}
