// mote: ir --after lower --verify
// The frames of a chain (docs/ir.md §2, "return … from"): a unit member
// (Result<(), E>, Ok at its plain return), a member that never returns
// plainly (Result<(), E>, and a trap after its Ok at the call), a member
// with a Result of its own and '?' in it (the hidden Result around its
// own), a target whose payload is its whole Result (pick: Err(e) built
// inside the payload), a target that is no Result (search: the payload
// is its u8, returned in a register; a trailing block written in it
// returns from it directly), and a target with a fn parameter, expanded
// inline in its caller, where the unwind lands.
enum E { Unit, Never, Nine, A }
enum Inner { Zero }

fn need(c: bool) {
    if !c {
        return E.Unit from top
    }
}

fn fail() -> never {
    return E.Never from top
}

fn plain(x: u8) -> Result<u8, Inner> {
    if x == 0 { Err(Inner.Zero) } else { Ok(x) }
}

fn sub(x: u8) -> Result<u8, Inner> {
    let y = plain(x)?
    if y == 9 {
        return E.Nine from top
    }
    Ok(y)
}

fn top(x: u8) -> Result<u8, E> {
    need(x != 3)
    if x == 4 {
        fail()
    }
    match sub(x) {
        Ok(v) => Ok(v),
        Err(_) => Ok(0),
    }
}

fn pick(x: u8) -> u8 {
    if x == 1 {
        return E.A from mixed
    }
    if x == 2 {
        return Ok(7) from mixed
    }
    x
}

fn mixed(x: u8) -> Result<u8, E> {
    Ok(pick(x))
}

fn visit(x: u8) {
    if x == 9 {
        return x from search
    }
}

fn each(xs: &[u8], f: fn(u8)) {
    for x in xs {
        f(x)
    }
}

fn search(xs: &[u8]) -> u8 {
    each(xs) { x => visit(x) }
    each(xs) { x =>
        if x > 200 {
            return x from search
        }
    }
    0
}

fn small(x: u8) -> u8 {
    if x > 10 {
        return E.A from guard
    }
    x
}

fn guard(f: fn(u8) -> u8, x: u8) -> Result<u8, E> {
    Ok(f(small(x)))
}

fn inc(x: u8) -> u8 { x + 1 }

fn use_guard(x: u8) -> Result<u8, E> {
    guard(inc, x)
}
