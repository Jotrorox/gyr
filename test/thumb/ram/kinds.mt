// mote: size --sim
// What #[ram] places (docs/thumb.md §15): every instance of a generic fn
// (`pick<u8>`, `pick<u32>`), the fn that implements a trait's method
// for a type (`apply`, called through the bound of `through`); each is
// marked in the table, and .ramtext is a line of its own after the bar (it
// costs SRAM and flash). What the program does not mark stays in flash.
// An async fn's poll function: test/rp2040/ram_async.mt.
static var out: u32 = 0

#[ram]
fn pick<T>(c: bool, a: T, b: T) -> T { if c { a } else { b } }

trait Apply {
    fn apply(&self, a: u32) -> u32
}

struct Doubler { k: u32 }

#[ram]
fn apply(d: &Doubler, a: u32) -> u32 { a *% d.k }

fn through<A: Apply>(x: &A, a: u32) -> u32 { x.apply(a) +% 1 }

fn main() {
    let d = Doubler { k: 2 }
    out = pick(out > 2, 3 as u8, 5) as u32 +% pick(out == 0, out, 9) +% through(&d, out)
}
