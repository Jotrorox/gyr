// mote: check
// doc.pdf's idiom: `if !ok { return Error.BadAge from load }` returns
// Err(Error.BadAge) from load, and the functions in between keep their
// plain signatures (docs/calls.md §5).
enum Error { Short, BadAge }
struct User { id: u8, age: u8 }
fn field(data: &[u8], i: usize) -> u8 {
    if i >= data.len() { return Error.Short from load }
    data[i]
}
fn parse_user(data: &[u8]) -> User {
    let age = field(data, 1)
    let ok = age < 150
    if !ok { return Error.BadAge from load }
    User { id: field(data, 0), age: age }
}
fn load(data: &[u8]) -> Result<User, Error> { Ok(parse_user(data)) }
fn main() {
    let r = load(&[1, 2])
}
