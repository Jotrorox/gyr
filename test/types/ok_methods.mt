// mote: check
// Functions taking the type first are its methods, auto-borrowed.
struct Counter { n: u8 }
fn bump(c: &mut Counter) { c.n +%= 1 }
fn get(c: &Counter) -> u8 { c.n }
fn f() -> u8 {
    var k = Counter { n: 0 }
    k.bump()
    k.get()
}
