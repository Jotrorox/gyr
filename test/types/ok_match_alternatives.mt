// mote: check
// One arm for several variants, binding the same name.
enum Level { Cold, Ok(i16), Hot(i16) }

fn f(l: Level) -> i16 {
    match l {
        Level.Ok(c) | Level.Hot(c) => c,
        Level.Cold => -1,
    }
}
