// mote: check
fn f() {
    // error@+1: cannot tell which Option 'None' is; give the binding a type
    let x = None
}
