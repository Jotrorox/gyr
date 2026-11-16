// mote: check
// [memory] net: more connections and sockets than the stack has bits for,
// a key it does not have, sizes that are not sizes (docs/net.md §3). The
// errors are in mote.toml.
use net

fn main() {
    net.init([0x02, 0, 0, 0, 0, 0x01])
}
