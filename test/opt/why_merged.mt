// mote: size --why sum<i8>
// A merged instance is kept as the function it was merged into.
fn sum<T: Int>(a: T, b: T) -> T { a +% b }

fn main() -> never {
    let x: u8 = sum(1, 2)
    let y: i8 = sum(-1, 2)
    loop {}
}
