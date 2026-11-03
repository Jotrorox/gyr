// mote: check
enum Level { Cold, Ok(i16), Hot(i16) }

fn f(l: Level) -> i16 {
    // error@+1: match on Level does not cover Level.Hot
    match l {
        Level.Cold => 0,
        Level.Ok(c) => c,
        Level.Hot(c) if c > 90 => c,
    }
}
