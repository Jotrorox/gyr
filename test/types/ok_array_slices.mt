// mote: check
// Slice patterns and ranges.
fn first(xs: &[u8]) -> u8 {
    match xs {
        [] => 0,
        [b'G', b'E', ..rest] => rest.len as u8,
        [x, ..] => x,
    }
}
fn tail(xs: &[u8; 8]) -> u8 { first(&xs[1..]) }
fn rep() -> [u8; 4] { [0; 4] }
