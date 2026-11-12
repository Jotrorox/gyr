// mote: check
// q<I,F> is fixed point: I + F bits, signed, the value's raw bits over 2^F
// (docs/bytes.md §4). Integer and decimal literals take its type from
// context; it has + and - (checked, wrapping and the Option forms),
// unary -, comparisons, and 'as' to and from an integer of its width,
// which keeps the raw bits.
struct Reading { celsius: q<8, 8>, gain: q<1, 7> }

fn warmer(a: q<8, 8>, by: q<8, 8>) -> q<8, 8> { a + by - 0.25 }

fn raw(a: q<8, 8>) -> i16 { a as i16 }

fn from_raw(r: i16) -> q<8, 8> { r as q<8, 8> }

fn check(r: Reading) -> bool {
    let t = warmer(r.celsius, 1)
    let w = t +% -1.5
    let o = t +? 0.5
    w < t && -t < 0 && o.is_some() && raw(from_raw(256)) == 256 && r.gain > 0.5
}
