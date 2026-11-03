// mote: check
enum Color { Red, Green, Blue }
fn f(c: Color) -> u8 {
    // error@+1: match on Color does not cover Color.Green, Color.Blue
    match c {
        Color.Red => 0,
    }
}
