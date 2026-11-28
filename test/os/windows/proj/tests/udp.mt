// mote: check
// os.socket.udp (docs/os.md §5) under .block(), where no executor runs:
// a datagram each way between two sockets on free ports of 127.0.0.1,
// its sender's port reported; a datagram cut to a short buffer. Run by
// ../../run.sh through `mote test`, on each host.
use os.socket
use os.socket.udp
use std.str

#[test]
fn a_datagram_each_way() {
    var a = udp.bind(socket.localhost(0)).unwrap()
    var b = udp.bind(socket.localhost(0)).unwrap()
    let pa = udp.local_addr(&a).unwrap().port
    let pb = udp.local_addr(&b).unwrap().port
    assert(pa != 0 && pb != 0 && pa != pb)
    udp.send_to(&mut a, "over", socket.localhost(pb)).block().unwrap()
    var buf: [u8; 16] = [0; 16]
    let r = udp.recv_from(&mut b, &mut buf).block().unwrap()
    assert(str.eq(&buf[0..r.len], "over") && r.peer.port == pa)
    assert(r.peer.ip[0] == 127 && r.peer.ip[3] == 1)
    udp.send_to(&mut b, "back", r.peer).block().unwrap()
    let s = udp.recv_from(&mut a, &mut buf).block().unwrap()
    assert(str.eq(&buf[0..s.len], "back"))
    udp.close(a)
    udp.close(b)
}

#[test]
fn a_datagram_cut_to_the_buffer() {
    var a = udp.bind(socket.localhost(0)).unwrap()
    var b = udp.bind(socket.localhost(0)).unwrap()
    let pb = udp.local_addr(&b).unwrap().port
    udp.send_to(&mut a, "a longer datagram", socket.localhost(pb)).block().unwrap()
    var buf: [u8; 4] = [0; 4]
    let r = udp.recv_from(&mut b, &mut buf).block().unwrap()
    assert(r.len == 4 && str.eq(&buf, "a lo"))
    udp.close(a)
    udp.close(b)
}
