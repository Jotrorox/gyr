// mote: check
fn f() {
    let x: u8 = 1
    // error@+1: cannot assign to 'x': it is declared with let; declare it with var
    x = 2
}
