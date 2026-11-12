// mote: ir --after lower --verify
// return e from f and '?' lower to one shape (docs/ir.md §2, "return …
// from"): byte's IR result is Result<u8, E>, as byte_try's is; a plain
// return sets Ok, the return from load sets Err; each call of a member
// is the check '?' makes, and load wraps the error as load_try does.
enum E { Short, Bad }

fn byte(data: &[u8], i: usize) -> u8 {
    if i >= data.len() {
        return E.Short from load
    }
    data[i]
}

fn load(data: &[u8]) -> Result<u8, E> {
    Ok(byte(data, 0))
}

fn byte_try(data: &[u8], i: usize) -> Result<u8, E> {
    if i >= data.len() {
        return Err(E.Short)
    }
    Ok(data[i])
}

fn load_try(data: &[u8]) -> Result<u8, E> {
    Ok(byte_try(data, 0)?)
}
