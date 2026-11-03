// mote: check
struct Point { x: i16, y: i16 }
fn f(p: Point) -> i16 {
    // error@+1: Point has no field 'z'
    p.z
}
