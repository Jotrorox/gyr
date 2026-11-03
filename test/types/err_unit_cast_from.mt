// mote: check
fn f(d: Duration) -> u32 {
    // error@+1: cannot convert Duration to u32 with 'as': units are opaque and made only by unit methods
    d as u32
}
