// mote: check
enum Level { Cold, Hot(i16) }
fn f() -> Level {
    // error@+1: 'Level.Hot' needs its payload
    Level.Hot
}
