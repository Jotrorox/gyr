// mote: check
// max = N bounds a grow-shrink array as well; it is the array's length,
// so pop and clear stay as they are.
fn f() -> Option<u8> {
    var q: [u8; >..<] = [7] max = 4
    q.push(8)
    q.clear()
    q.push(9)
    q.pop()
}
