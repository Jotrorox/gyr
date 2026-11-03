// mote: check
// error@+1: function 'main' is declared '-> never' but its body can finish; end it with a loop
fn main() -> never {
    let x: u8 = 1
}
