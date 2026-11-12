// mote: size --driver leaky
// doc.pdf: "A driver is written against hal.traits, never against a part
// or a host" (docs/drivers.md §4).
use leaky

fn main() -> never {
    leaky.settle()
    loop {}
}
