// mote: check
struct Point { x: i16, y: i16 }
fn f(p: Point, q: Point) -> bool {
    // error@+1: cannot compare Point values with '=='
    p == q
}
