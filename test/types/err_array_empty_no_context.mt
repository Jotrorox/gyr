// mote: check
fn f() {
    // error@+1: cannot tell which array '[]' is; give the binding a type
    let e = []
}
