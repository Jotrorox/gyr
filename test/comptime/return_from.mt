// mote: check --comptime
// return e from f at compile time (docs/comptime.md): the return leaves
// every running call up to the innermost call of f, whose result it is
// (Err(e) for a bare error of f's Result); a frame in between gives up
// its own value, a loop in between ends.
enum Error { Short, BadAge }

fn byte(data: &[u8], i: usize) -> u8 {
    if i >= data.len() {
        return Error.Short from load
    }
    data[i]
}

fn age(data: &[u8]) -> u8 {
    var a: u8 = 0
    for i in 0..data.len() {
        a = byte(data, i + 1)
        if a > 150 {
            return Error.BadAge from load
        }
    }
    a
}

fn load(data: &[u8]) -> Result<u8, Error> {
    Ok(age(data))
}

#[recursive(max_depth = 4)]
fn nest(d: u8) -> u8 {
    level(d) + 1
}

#[recursive(max_depth = 4)]
fn level(d: u8) -> u8 {
    if d == 0 {
        return 10 from nest
    }
    nest(d - 1) * 2
}

const SHORT: Result<u8, Error> = load(&[1, 2])
const OLD: Result<u8, Error> = load(&[1, 200, 3])
const NEST: u8 = nest(2)
