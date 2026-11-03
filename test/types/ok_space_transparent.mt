// mote: check
// References read as their target: no * and no ->.
struct Point { x: i16, y: i16 }
fn len2(p: &Point) -> i16 { p.x * p.x + p.y * p.y }
fn f() -> u8 {
    let v: u8 = 7
    let r = &v
    let w: u8 = r
    w +% r
}
