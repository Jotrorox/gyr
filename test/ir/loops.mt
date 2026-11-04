// mote: ir --after lower --verify
// Loops are phi-free: the counter is one register, written before the
// loop and again in it. `for` over a range compares before each turn and
// needs no check on its own increment; an untyped range counts in usize.
fn sum_to(n: u8) -> u16 {
    var i: u8 = 0
    var s: u16 = 0
    while i < n {
        s += i as u16
        i += 1
    }
    s
}
fn first_zero(xs: &[u8]) -> usize {
    var i: usize = 0
    let n = loop {
        if i == xs.len { break i }
        if xs[i] == 0 { break i }
        i += 1
    }
    n
}
fn odd_sum(n: u8) -> u8 {
    var s: u8 = 0
    for i in 0..n {
        if i % 2 == 0 { continue }
        s +%= i
    }
    s
}
fn table() -> [u8; 8] {
    var t: [u8; 8] = [0; 8]
    for i in 0..8 { t[i] = i as u8 }
    t
}
fn forever() -> never {
    var n: u8 = 0
    loop { n +%= 1 }
}
