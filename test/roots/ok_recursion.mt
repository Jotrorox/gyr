// mote: check --roots
// Summaries of recursive functions settle by iteration.
#[recursive(max_depth = 4)]
fn walk(n: u8, a: &u8, b: &u8) -> &u8 {
    if n == 0 { a } else { walk(n - 1, b, a) }
}

fn main() -> u8 {
    let x: u8 = 1
    let y: u8 = 2
    walk(3, &x, &y) +% 0
}
