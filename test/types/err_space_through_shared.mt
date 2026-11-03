// mote: check
struct Point { x: i16, y: i16 }
fn f(p: &Point) {
    // error@+1: cannot write through a & reference; it needs &mut
    p.x = 1
}
