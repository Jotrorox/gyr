// mote: check
// &mut of any member is a &mut [T], and also a &[T].
fn sum(xs: &[u8]) -> u8 {
    var t: u8 = 0
    for x in xs { t +%= x }
    t
}

fn fill(xs: &mut [u8]) { xs[0] = 1 }
fn f() -> u8 {
    var buf: [u8; ..16] = []
    fill(&mut buf)
    sum(&mut buf)
}
