// mote: check --host macos-aarch64
// std.tls without [std] features = { net = ["tls"] } in mote.toml: the
// use is the one error (docs/tls.md §1).
use std.tls // error@+0: std.tls is behind a feature: name it in mote.toml, [std] features = { net = ["tls"] } (docs/tls.md §1)

fn main() {
    let z: [u8; 32] = [0; 32]
    let _ = tls.x25519_is_zero(&z)
}
