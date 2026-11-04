// mote: size --why sum
// A generic function is named by its instances: each kept one gets its
// chain. sum<i16> is reached only through twice; an interrupt handler is
// an entry point like main.
fn sum<T: Int>(a: T, b: T) -> T { a +% b }
fn twice(x: i16) -> i16 { sum(x, x) }

#[isr(INT0)]
fn edge() {
    let a: u8 = sum(1, 2)
    let b = twice(3)
}

fn main() -> never { loop {} }
