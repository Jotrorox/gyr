// mote: check
// A function carries the returns of one chain (docs/calls.md §5): its
// hidden result has one payload. Nesting is fine (deep returns from
// outer through inner, which is the target of a chain of its own); a
// function that returns to two targets is refused at its name.
enum E { A, B }

fn deep(x: u8) -> u8 {
    if x == 2 {
        return E.B from outer
    }
    x
}

fn shallow(x: u8) -> u8 {
    if x == 3 {
        return E.A from inner
    }
    x
}

// error@+1: 'both' is on the chains of both 'outer' and 'inner' (both); a function can carry one 'return ... from'
fn both(x: u8) -> u8 {
    if x == 0 {
        return E.A from inner
    }
    if x == 1 {
        return E.B from outer
    }
    x
}

fn inner(x: u8) -> Result<u8, E> {
    Ok(deep(x) + shallow(x) + both(x))
}

fn outer(x: u8) -> Result<u8, E> {
    let a = inner(x)
    Ok(x)
}

fn main() {
    let r = outer(3)
}
