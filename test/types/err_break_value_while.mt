// mote: check
fn f(c: bool) {
    while c {
        // error@+1: only 'loop' can break with a value
        break 1
    }
}
