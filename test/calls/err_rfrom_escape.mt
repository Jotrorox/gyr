// mote: check
// doc.pdf: "every call of the returning function must lie inside an f
// call, so nothing goes uncaught" (docs/calls.md §5). The walk back from
// each `return … from load` stops at load; a caller where no call of load
// can be active (main, a test) is the escape, named at its call with the
// path down to the return. A function called both inside load and
// outside it (field) is on the chain, and the outside call is the error.
enum Error { Short, Bad }

fn field(data: &[u8], i: usize) -> u8 {
    if i >= data.len() {
        return Error.Short from load
    }
    data[i]
}

fn pair(data: &[u8]) -> u16 {
    (field(data, 0) as u16) << 8 | field(data, 1) as u16
}

fn load(data: &[u8]) -> Result<u16, Error> {
    Ok(pair(data))
}

fn first(data: &[u8]) -> u8 {
    field(data, 0)
}

#[test]
fn pair_of_two() {
    let d: [u8; 2] = [1, 2]
    // error@+1: call of 'pair' outside any call of 'load': 'pair' can return from it (pair_of_two -> pair -> field)
    let p = pair(&d)
}

fn main() {
    let d: [u8; 2] = [1, 2]
    let r = load(&d)
    // error@+1: call of 'first' outside any call of 'load': 'first' can return from it (main -> first -> field)
    let f = first(&d)
    if f == 0 {
        // error@+1: 'return ... from load' outside any call of 'load': 'main' does not run inside one
        return Error.Bad from load
    }
}
