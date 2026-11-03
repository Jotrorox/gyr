// mote: check
// Tuple fields by position.
fn f(t: (u8, (u16, bool))) -> u16 {
    if t.1.1 { t.0 as u16 + t.1.0 } else { 0 }
}
