// mote: check
// [memory] net is a table of the stack's sizes (docs/net.md §3). The error
// is in mote.toml.
use net

fn main() {
    net.init([0x02, 0, 0, 0, 0, 0x01])
}
