// mote: check
fn sum(xs: &[u8]) -> u8 {
    var t: u8 = 0
    for x in xs { t +%= x }
    t
}

fn f() -> u8 {
    let a: [u8; 4] = [1, 2, 3, 4]
    // error@+1: expected &[u8], found [u8; 4]; borrow it with '&'
    sum(a)
}
