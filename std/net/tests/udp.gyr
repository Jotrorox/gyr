// UDP both ways (RFC 768; docs/net.md §7).
use std.test
use std.test.net as mock
use net

// "hello" from this host's port 5000 to 10.0.0.1:7777, the stack's first
// packet. The IPv4 words 4500 0021 0001 4000 4011 (checksum) 0a00 0002
// 0a00 0001 sum to d936: checksum 26c9. The UDP checksum is over the
// pseudo-header 0a00 0002 0a00 0001 0011 000d, the header 1388 1e61 000d
// (checksum) and the data 6865 6c6c 6f00: the sum is 1_89e8, folded 89e9,
// checksum 7616. 47 bytes, padded to 60.
const HELLO_OUT: [u8; 60] = [
    0x02, 0, 0, 0, 0, 0xAA, 0x02, 0, 0, 0, 0, 0x01, 0x08, 0x00,
    0x45, 0x00, 0x00, 0x21, 0x00, 0x01, 0x40, 0x00, 0x40, 0x11, 0x26, 0xC9,
    10, 0, 0, 2, 10, 0, 0, 1,
    0x13, 0x88, 0x1E, 0x61, 0x00, 0x0D, 0x76, 0x16,
    0x68, 0x65, 0x6C, 0x6C, 0x6F,
    0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0]

// "hello" the other way, 10.0.0.1:7777 to port 5000: the same words in
// another order, so the same checksum; the IPv4 header as the peer makes
// it (identification 1234, no flags): sum ab69, checksum 5496.
const HELLO_IN: [u8; 47] = [
    0x02, 0, 0, 0, 0, 0x01, 0x02, 0, 0, 0, 0, 0xAA, 0x08, 0x00,
    0x45, 0x00, 0x00, 0x21, 0x12, 0x34, 0x00, 0x00, 0x40, 0x11, 0x54, 0x96,
    10, 0, 0, 1, 10, 0, 0, 2,
    0x1E, 0x61, 0x13, 0x88, 0x00, 0x0D, 0x76, 0x16,
    0x68, 0x65, 0x6C, 0x6C, 0x6F]

static var DATA: [u8; 200] = [0; 200]

#[test]
fn udp_send() {
    let dev = device()
    start(dev)
    var u = net.udp(5000).unwrap()
    assert(u.port() == 5000)
    assert(u.try_send_to(PEER, 7777, "hello").is_ok())
    // one datagram at a time is with the stack
    assert(u.try_send_to(PEER, 7777, "again") == Err(net.Error.Again))
    tick(dev, 1)
    assert(dev.take(&mut F))
    assert(same(&F, &HELLO_OUT))
    assert(quiet(dev))
    assert(u.try_send_to(PEER, 7777, "again").is_ok())
}

#[test]
fn udp_receive() {
    let dev = device()
    start(dev)
    var u = net.udp(5000).unwrap()
    assert(u.try_recv_from(&mut DATA) == Err(net.Error.Again))
    udp(&MAC, PEER, 7777, US, 5000, "hello")
    assert(same(&B, &HELLO_IN))          // the builder against the literal
    dev.put(&HELLO_IN)
    net.service(dev, 1, 1).block()
    assert(quiet(dev))
    match u.try_recv_from(&mut DATA) {
        Ok(d) => {
            assert(d.addr == PEER && d.port == 7777 && d.len == 5)
            assert(same(&DATA[0..5], "hello"))
        }
        Err(_) => assert(false),
    }
    assert(u.try_recv_from(&mut DATA) == Err(net.Error.Again))
}

#[test]
fn udp_queue_keeps_order_and_bounds() {
    let dev = device()
    start(dev)
    var u = net.udp(5000).unwrap()
    // the queue is 128 bytes, 8 of them a datagram's header: 40 + 40
    // bytes of data fit, a third 40 do not
    var k: u8 = 0
    while k < 3 {
        var i: usize = 0
        while i < 40 {
            DATA[i] = k * 50 + i as u8
            i += 1
        }
        udp(&MAC, PEER, 7000 + k as u16, US, 5000, &DATA[0..40])
        feed(dev, 1)
        k += 1
    }
    assert(net.stats().drop_udp == 1)
    // cut to the caller's buffer: the first 10 bytes of the first
    match u.try_recv_from(&mut DATA[100..110]) {
        Ok(d) => assert(d.port == 7000 && d.len == 10 && DATA[100] == 0 && DATA[109] == 9),
        Err(_) => assert(false),
    }
    match u.try_recv_from(&mut DATA[100..200]) {
        Ok(d) => assert(d.port == 7001 && d.len == 40 && DATA[100] == 50 && DATA[139] == 89),
        Err(_) => assert(false),
    }
    assert(u.try_recv_from(&mut DATA) == Err(net.Error.Again))
}

#[test]
fn udp_checksum() {
    let dev = device()
    start(dev)
    var u = net.udp(5000).unwrap()
    udp(&MAC, PEER, 7777, US, 5000, "hello")
    B[46] = 0x70                          // "hellp"
    feed(dev, 1)
    assert(net.stats().drop_sum == 1)
    assert(u.try_recv_from(&mut DATA) == Err(net.Error.Again))
    // a checksum of zero says the sender made none (RFC 768)
    udp(&MAC, PEER, 7777, US, 5000, "hello")
    B[46] = 0x70
    bset16(40, 0)
    feed(dev, 1)
    match u.try_recv_from(&mut DATA) {
        Ok(d) => assert(d.len == 5 && DATA[4] == 0x70),
        Err(_) => assert(false),
    }
}

#[test]
fn udp_no_socket() {
    let dev = device()
    start(dev)
    var u = net.udp(5000).unwrap()
    udp(&MAC, PEER, 7777, US, 5001, "hello")
    feed(dev, 1)
    assert(quiet(dev))              // dropped: the stack sends no ICMP errors
    assert(net.stats().drop_udp == 1)
    assert(u.try_recv_from(&mut DATA) == Err(net.Error.Again))
}

#[test]
fn udp_broadcast() {
    let dev = device()
    start(dev)
    var u = net.udp(5000).unwrap()
    // to every host, and to every host of this network
    udp(&ALL, PEER, 7777, 0xFFFF_FFFF, 5000, "all")
    feed(dev, 1)
    udp(&ALL, PEER, 7777, 0x0A00_00FF, 5000, "net")
    feed(dev, 1)
    assert(u.try_recv_from(&mut DATA).is_ok() && DATA[0] == 0x61)
    assert(u.try_recv_from(&mut DATA).is_ok() && DATA[0] == 0x6E)
    // and sent to every station, with no ARP
    assert(u.try_send_to(0xFFFF_FFFF, 7777, "hi").is_ok())
    tick(dev, 2)
    assert(dev.take(&mut F))
    assert(same(&F[0..6], &ALL) && f32(30) == 0xFFFF_FFFF && f16(36) == 7777)
}

#[test]
fn udp_sockets() {
    let dev = device()
    start(dev)
    var a = net.udp(5000).unwrap()
    assert(net.udp(5000).err() == Some(net.Error.InUse))
    var b = net.udp(0).unwrap()          // a port of the stack's choosing
    assert(b.port() >= 49152)
    assert(net.udp(5002).err() == Some(net.Error.NoSlots))   // [memory] net: sockets = 2
    // larger than [memory] net's udp = "128 B"
    assert(a.try_send_to(PEER, 7777, &DATA[0..129]) == Err(net.Error.TooLong))
    assert(a.try_send_to(PEER, 7777, &DATA[0..128]).is_ok())
    tick(dev, 1)
    assert(dev.take(&mut F))
    assert(ip_ok(17, PEER) && f16(38) == 136)
    assert(ck(&F, 34, 34 + 136, pseudo(US, PEER, 17, 136)) == 0)
    a.unbind()
    let c = net.udp(5000)
    assert(c.is_ok())
}
