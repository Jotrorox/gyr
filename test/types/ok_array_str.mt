// mote: check
// "..." and b"..." as Str and as byte slices.
fn f() {
    let s: Str = "hello"
    let b: &[u8] = b"line\n"
    let line: [u8; ..64] = "abc"
    let st = line.as_str()
}
