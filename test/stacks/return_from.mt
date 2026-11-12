// mote: size --stacks
// return e from f unwinds through frames that hold growing arrays
// (docs/stacks.md §7): each frame on the way leaves by its own return,
// so each resets its stack's top exactly like a plain return. 'parse'
// keeps a list of values; 'item' a scratch copy of the digits it reads;
// an item over 200 returns Big from parse, past item. 300 parses, each
// leaving arrays on a checked stack: a mark left behind would trap.
enum Bad { Big }

fn item(v: u8) -> u8 {
    var digits: [u8; >..] = []
    var n = v
    while n > 0 {
        digits.push(n % 10)
        n = n / 10
    }
    if v > 200 { return Bad.Big from parse }
    digits.len() as u8
}

fn parse(vs: &[u8]) -> Result<u16, Bad> {
    var lens: [u8; >..] = []
    for v in vs { lens.push(item(v)) }
    var s: u16 = 0
    for l in lens { s += l as u16 }
    Ok(s)
}

fn main() {
    let good: [u8; 4] = [5, 15, 150, 9]
    let bad: [u8; 4] = [5, 250, 7, 8]
    var ok: u16 = 0
    var big: u16 = 0
    for _ in 0..300 {
        match parse(&good) {
            Ok(s) => { ok += s }
            Err(_) => {}
        }
        match parse(&bad) {
            Ok(_) => {}
            Err(Bad.Big) => { big += 1 }
        }
    }
    assert(ok == 300 * 7)
    assert(big == 300)
}
