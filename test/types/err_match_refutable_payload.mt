// mote: check
enum Shape { Rect(u8, u8), Dot }
fn f(s: Shape) -> u8 {
    // error@+1: match on Shape does not cover Shape.Rect
    match s {
        Shape.Rect(0, h) => h,
        Shape.Dot => 0,
    }
}
