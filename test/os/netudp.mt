// mote: check --host macos-aarch64
// std.net's UDP sockets on a host (docs/net.md §14): the Tier 3
// implementation of net.udp, send_to and recv_from over std.os, the same
// names and types as Mote's own stack's on a part. Two sockets on free
// ports exchange a datagram each way through the loopback interface, and
// a socket on a port that is taken is Err(InUse). run.sh runs it on both
// AArch64 hosts.
use net
use os.stdio
use std.fmt

async fn main() {
    var a = net.udp(0).unwrap()
    var b = net.udp(0).unwrap()
    let lo = net.ip(127, 0, 0, 1)
    (await a.send_to(lo, b.port(), "ping")).unwrap()
    var buf: [u8; 16] = [0; 16]
    let f = (await b.recv_from(&mut buf)).unwrap()
    var line: [u8; 80] = [0; 80]
    let n = fmt.write(&mut line, "b got {} from {}.{}.{}.{}, a's port: {}\n", &buf[0..f.len], f.addr >> 24,
        (f.addr >> 16) & 255, (f.addr >> 8) & 255, f.addr & 255, f.port == a.port()).unwrap()
    stdio.out(&line[0..n])
    (await b.send_to(f.addr, f.port, "pong")).unwrap()
    let g = (await a.recv_from(&mut buf)).unwrap()
    let m = fmt.write(&mut line, "a got {}\n", &buf[0..g.len]).unwrap()
    stdio.out(&line[0..m])
    let taken = match net.udp(a.port()) {
        Err(net.Error.InUse) => true,
        Err(_) => false,
        Ok(c) => {
            c.unbind()
            false
        }
    }
    let k = fmt.write(&mut line, "a's port again: InUse {}\n", taken).unwrap()
    stdio.out(&line[0..k])
    a.unbind()
    b.unbind()
}
