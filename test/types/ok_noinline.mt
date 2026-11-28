// mote: check
// #[noinline] on a fn: accepted, and nothing else changes for the checker
// (docs/passes.md §9).

#[noinline]
fn twice(x: u8) -> u8 {
    x +% x
}

fn main() {
    let _ = twice(3)
}
