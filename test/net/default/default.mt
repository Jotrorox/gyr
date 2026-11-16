// mote: check
// The stack as mote.toml leaves it (docs/net.md §3): test/net/run.sh locks
// its `mote size` line, four connections.
use net

fn main() -> never {
    net.init([0x02, 0, 0, 0, 0, 0x01])
    net.set_addr(net.ip(10, 0, 0, 2), net.ip(255, 255, 255, 0), 0)
    var frame: [u8; ..1514] = []
    var out: [u8; ..1514] = []
    let _ = net.input(&frame, 0, &mut out)
    let _ = net.output(net.poll(0), &mut out)
    loop {}
}
