// mote: check
// A pattern that cannot fail covers everything, whatever its shape.
struct Point { x: i16, y: i16 }
fn f(p: Point) -> i16 {
    match p {
        Point { x: 0, y } => y,
        Point { x, y } => x + y,
    }
}
fn g(t: (u8, bool)) -> u8 {
    match t {
        (0, _) => 1,
        (n, _) => n,
    }
}
