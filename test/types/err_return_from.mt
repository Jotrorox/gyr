// mote: check
enum E { Bad }
fn load() -> u8 { 0 }
fn f() -> u8 {
    // error@+1: 'return ... from' is not in Phase 1; return a Result and use '?'
    return E.Bad from load
}
