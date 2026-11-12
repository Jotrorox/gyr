// mote: check
// Recursion (docs/calls.md §5): through the target, the return reaches
// the innermost active call; among members, the walk visits each once.
enum E { Bottom }

#[recursive(max_depth = 4)]
fn nest(d: u8) -> Result<u8, E> {
    Ok(level(d))
}

#[recursive(max_depth = 4)]
fn level(d: u8) -> u8 {
    if d == 0 {
        return E.Bottom from nest
    }
    match nest(d - 1) {
        Ok(v) => v + 1,
        Err(_) => 100,
    }
}

#[recursive(max_depth = 8)]
fn count(d: u8) -> u8 {
    if d > 7 {
        return E.Bottom from total
    }
    if d == 0 { 0 } else { count(d - 1) + 1 }
}

fn total(d: u8) -> Result<u8, E> {
    Ok(count(d))
}

fn main() {
    let a = nest(2)
    let b = total(3)
}
