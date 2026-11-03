// mote: check
// A capped array through &mut, pushed and measured.
fn add(b: &mut [u8; ..64], x: u8) -> bool {
    let r: Option<()> = b.push(x)
    r.is_some()
}
fn f() -> bool {
    var line: [u8; ..64] = []
    add(&mut line, b'x')
}
