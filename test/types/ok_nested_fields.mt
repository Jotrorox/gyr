// mote: check
// Assignment into nested fields and elements of a var.
struct Inner { a: u8, xs: [u8; 4] }
struct Outer { inner: Inner, n: u16 }
fn f() -> u8 {
    var o = Outer { inner: Inner { a: 0, xs: [0; 4] }, n: 0 }
    o.inner.a = 1
    o.inner.xs[2] = 3
    o.n += 1
    o.inner.a +% o.inner.xs[2]
}
