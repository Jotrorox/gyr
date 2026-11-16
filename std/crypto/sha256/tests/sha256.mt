use std.crypto.sha256

const ABC: [u8; 3] = "abc"

#[test]
fn abc() {
    var s = sha256.new()
    s.update(&ABC)
    let d = s.finish()
    assert(d[0] == 0xba && d[1] == 0x78 && d[31] == 0xad)
}
