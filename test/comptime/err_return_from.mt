// mote: check --comptime
// A return from f that finds no running call of f at compile time
// (docs/comptime.md): the static check of docs/calls.md §5 looks at
// function bodies, and a constant's value is none.
enum Error { Short }

fn byte(data: &[u8], i: usize) -> u8 {
    if i >= data.len() {
        return Error.Short from load
    }
    data[i]
}

fn load(data: &[u8]) -> Result<u8, Error> {
    Ok(byte(data, 0))
}

const FIRST: Result<u8, Error> = load(&[])
// error@+1: 'return ... from load' found no call of 'load' inside the value of 'EMPTY'
const EMPTY: u8 = byte(&[], 0)

fn main() {
    // error@+1: 'return ... from load' found no call of 'load' inside this comptime expression
    let b = comptime byte(&[], 1)
}
