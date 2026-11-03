// mote: check
// Record and tuple payloads in patterns.
enum Shape { Circle { r: u8 }, Rect(u8, u8), Dot }
fn area(s: Shape) -> u16 {
    match s {
        Shape.Circle { r } => r as u16 * 3,
        Shape.Rect(w, h) => w as u16 * h as u16,
        Shape.Dot => 0,
    }
}
