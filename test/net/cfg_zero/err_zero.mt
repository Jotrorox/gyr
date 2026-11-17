// mote: check
// [memory] net: connections is 1 to 128 (docs/net.md §3). The error is in
// mote.toml.
use net

fn main() {
    net.init([0x02, 0, 0, 0, 0, 0x01])
}
