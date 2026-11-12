// mote: check
// Chains nest (docs/calls.md §5): deep returns from outer through inner,
// which is on outer's chain and the target of its own; shallow returns
// from inner, the innermost frame of that name. Every walk back stops at
// its target, so nothing escapes.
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

fn inner(x: u8) -> Result<u8, E> {
    Ok(deep(x) + shallow(x))
}

fn outer(x: u8) -> Result<u8, E> {
    let a = inner(x)
    Ok(x)
}

fn main() {
    let r = outer(3)
}
