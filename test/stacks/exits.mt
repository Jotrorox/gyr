// mote: size --stacks
// Every way out of a scope frees its arrays (docs/stacks.md §7): the end
// of a block, return, break, continue, and the error of '?'. Each
// function below is called 300 times and leaves its array by one of
// them; a mark not reset on the way would leak its bytes, and the checked
// stack (the pushes run in while loops) would trap within a few calls.
fn fill(n: u8) -> u16 {
    var xs: [u8; >..] = []
    var i: u8 = 0
    while i < n {
        xs.push(i)
        i += 1
    }
    xs.len() as u16
}

fn early(n: u8) -> u16 {
    var xs: [u8; >..] = []
    var i: u8 = 0
    while true {
        xs.push(i)
        i += 1
        if i == n { return xs.len() as u16 }
    }
    0
}

fn breaks(n: u8) -> u16 {
    var total: u16 = 0
    var k: u8 = 0
    while true {
        var xs: [u8; >..] = []
        var i: u8 = 0
        while i < n {
            xs.push(i)
            i += 1
        }
        k += 1
        if k == 3 { break }
        if k == 1 { continue }
        total += xs.len() as u16
    }
    total
}

fn checked(n: u8) -> Result<u16, u8> {
    var xs: [u8; >..] = []
    var i: u8 = 0
    while i < n {
        xs.push(i)
        i += 1
    }
    if n > 4 { return Err(n) }
    Ok(xs.len() as u16)
}

fn tries(n: u8) -> Result<u16, u8> {
    var ys: [u8; >..] = []
    var i: u8 = 0
    while i < n {
        ys.push(i)
        i += 1
    }
    let v = checked(n)?
    Ok(v + ys.len() as u16)
}

fn main() {
    var sum: u16 = 0
    for _ in 0..300 {
        sum +%= fill(5)
        sum +%= early(5)
        sum +%= breaks(5)
        sum +%= tries(3).unwrap_or(0)
        sum +%= tries(6).unwrap_or(1)
    }
    assert(sum == 300 * 22)
}
