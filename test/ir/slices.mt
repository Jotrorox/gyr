// mote: ir --after lower --verify
// A slice is one register (pointer and length). Slicing checks lo <= hi
// and hi <= len (check_le) and makes the slice with mkslice; a borrowed
// [T; N] becomes a slice the same way. Slice and string patterns compare
// the length, then the elements.
fn sum(xs: &[u8]) -> u8 {
    var t: u8 = 0
    for x in xs { t +%= x }
    t
}

fn middle(xs: &[u8; 8], lo: usize, hi: usize) -> u8 { sum(&xs[lo..hi]) }
fn tail(xs: &[u8; 8]) -> u8 { sum(&xs[1..]) }
fn head(xs: &[u8], n: usize) -> u8 { sum(&xs[..n]) }
fn whole() -> u8 {
    let a: [u8; 3] = [1, 2, 3]
    sum(&a) +% sum(&[4, 5])
}

fn first(xs: &[u8]) -> u8 {
    match xs {
        [] => 0,
        [b'G', b'E', ..rest] => rest.len as u8,
        [x, ..] => x,
    }
}

fn last2(xs: &[u8]) -> u8 {
    match xs {
        [.., a, b] => a +% b,
        _ => 0,
    }
}

fn route(path: &[u8]) -> u8 {
    match path {
        "/" => 1,
        "/led" => 2,
        _ => 0,
    }
}

fn greeting() -> u8 {
    let s: &[u8] = "hi\n"
    let fixed: [u8; 2] = "ok"
    first(s) +% fixed[0]
}

fn texts() {
    let s: Str = "hello"
    var line: [u8; ..8] = "abc"
    let st = line.as_str()
}
