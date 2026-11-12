// mote: size --stacks
// A generic function's growing array (docs/stacks.md §4): its element size
// is the instance's, which the front end does not know, so its stack is
// checked; each instance's push compares with the limit using its own
// element size. The arrays of main stay on a proven stack of their own.
fn reversed<T>(xs: &[T], out: &mut [T; >..]) {
    var tmp: [T; >..] = []
    for x in xs { tmp.push(x) }
    var i = tmp.len()
    while i > 0 {
        i -= 1
        out.push(tmp[i])
    }
}

fn main() {
    let src: [u16; 3] = [1, 2, 3]
    var a: [u16; >..] = [] max = 3
    reversed(&src, &mut a)
    let bytes: [u8; 2] = [9, 8]
    var b: [u8; >..] = [] max = 2
    reversed(&bytes, &mut b)
    assert(a[0] == 3)
    assert(a[2] == 1)
    assert(b[0] == 8)
}
