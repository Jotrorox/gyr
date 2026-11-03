// mote: check
fn fill(xs: &mut [u8]) {}
fn f() {
    let b: [u8; 4] = [0; 4]
    // error@+1: cannot borrow as &mut 'b': it is declared with let; declare it with var
    fill(&mut b)
}
