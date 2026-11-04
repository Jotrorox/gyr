// mote: ir --after lower --verify
// Option and Result are aggregates in memory: constructors write the tag
// and the payload in place, methods read the tag (get_tag) and branch,
// and `?` returns the Err through the function's own result.
enum E { Bad, Worse }

fn find(xs: &[u8], v: u8) -> Option<usize> {
    for i in 0..xs.len {
        if xs[i] == v { return Some(i) }
    }
    None
}

fn or_zero(o: Option<u8>) -> u8 { if o.is_some() { o.unwrap_or(0) } else { 0 } }
fn to_result(o: Option<u8>) -> Result<u8, E> { o.ok_or(E.Bad) }
fn to_option(r: Result<u8, E>) -> Option<u8> { if r.is_err() { None } else { r.ok() } }
fn error_of(r: Result<u8, E>) -> Option<E> { r.err() }
fn is_none(o: Option<u8>) -> bool { o.is_none() }
fn is_ok(r: Result<u16, E>) -> bool { r.is_ok() }

fn check(x: u8) -> Result<u8, E> {
    if x > 200 { return Err(E.Worse) }
    Ok(x)
}

fn twice(x: u8) -> Result<u8, E> {
    let a = check(x)?
    let b = check(a +% 1)?
    Ok(a +% b)
}

fn first(o: Option<u8>) -> u8 {
    if let Some(v) = o {
        v
    } else {
        7
    }
}

fn drain(o: Option<u8>) -> u8 {
    var n: u8 = 0
    while let Some(v) = o {
        n +%= v
        if n > 10 { break }
    }
    n
}
