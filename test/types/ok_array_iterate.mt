// mote: check
// for over arrays, borrowed arrays and ranges.
fn f(table: [u8; 4], r: &[u16]) -> u16 {
    var t: u16 = 0
    for x in table { t += x as u16 }
    for y in r { t += y }
    for i in 0..4 { t += table[i] as u16 }
    t
}
