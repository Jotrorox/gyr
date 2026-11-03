// mote: check
enum Level { Cold, Hot }
fn f() -> Level {
    // error@+1: enum 'Level' has no variant 'Warm'
    Level.Warm
}
