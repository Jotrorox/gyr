// mote: check
// Tuples and destructuring.
struct Point { x: i16, y: i16 }
fn f() -> i16 {
    let (a, b) = (1 as u8, true)
    let Point { x, y: py } = Point { x: 1, y: 2 }
    let [first, ..rest] = [x, py]
    if b { first } else { a as i16 }
}
