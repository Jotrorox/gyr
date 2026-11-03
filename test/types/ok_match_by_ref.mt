// mote: check
// Matching through a reference.
enum Level { Cold, Hot(i16) }
fn f(l: &Level) -> i16 {
    match l {
        Level.Cold => 0,
        Level.Hot(t) => t,
    }
}
