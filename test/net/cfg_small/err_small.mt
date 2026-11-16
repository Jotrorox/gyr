// mote: check
// [memory] net: a connection's buffers are 64 B to 16 KB each, a socket's
// 64 B to 1472 B (docs/net.md §3). The errors are in mote.toml.
use net

fn main() {
    net.init([0x02, 0, 0, 0, 0, 0x01])
}
