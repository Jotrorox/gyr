// mote: check
// doc.pdf: a recursive function cannot hold a growable value across the
// recursive call (docs/stacks.md §3.5): each call's array would sit on
// the one before it, so the stack would grow with the depth.
#[recursive(max_depth = 4)]
fn walk(n: u8) -> u8 {
    var path: [u8; >..] = [n]
    if n == 0 { return 0 }
    // error@+1: a recursive function cannot hold a growing array across its recursive call: 'path' is in scope at this call of 'walk'
    let d = walk(n - 1)
    d + path.len() as u8
}

fn main() {
    let _ = walk(3)
}
