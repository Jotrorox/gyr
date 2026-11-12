// mote: ir --verify --after async
// .block() on a call that never suspends whose result is an aggregate
// (docs/async.md §10): `read`'s Result comes back through its sret
// parameter, so the block's destination becomes the call's; and `twice`,
// whose only blocks (`get`'s, which stage flatten copied into it) are
// such calls, never suspends once they are calls, so its own block is a
// call too (the pass runs until nothing changes): no machine is left.
enum E { Nack }

async fn read(n: u8) -> Result<u8, E> {
    if n == 0 {
        return Err(E.Nack)
    }
    Ok(n)
}

fn get(n: u8) -> Result<u8, E> { read(n).block() }

async fn twice(n: u8) -> Result<u8, E> {
    let a = get(n)?
    let b = get(a)?
    Ok(a +% b)
}

fn main() -> u8 {
    match twice(3).block() {
        Ok(v) => v,
        Err(_) => 0,
    }
}
