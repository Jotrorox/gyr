// ARP (RFC 826; docs/net.md §5): the reply to a request for this host,
// the request the stack makes and its retries, the gateway for an address
// beyond the mask, what is learned from whom, and the cache's expiry.

use std.test
use std.test.net as mock
use net

// "Who has 10.0.0.2? Tell 10.0.0.1", as 02:00:00:00:00:aa broadcasts it:
// hardware type 1, protocol 0x0800, lengths 6 and 4, opcode 1.
const WHO_HAS_US: [u8; 42] = [
    0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0x02, 0, 0, 0, 0, 0xAA, 0x08, 0x06,
    0, 1, 0x08, 0, 6, 4, 0, 1,
    0x02, 0, 0, 0, 0, 0xAA, 10, 0, 0, 1,
    0, 0, 0, 0, 0, 0, 10, 0, 0, 2]

// The reply: opcode 2, the sender this host, the target the asker, sent
// to the asker's station; padded to the 60 bytes of the shortest frame.
const IS_AT_US: [u8; 60] = [
    0x02, 0, 0, 0, 0, 0xAA, 0x02, 0, 0, 0, 0, 0x01, 0x08, 0x06,
    0, 1, 0x08, 0, 6, 4, 0, 2,
    0x02, 0, 0, 0, 0, 0x01, 10, 0, 0, 2,
    0x02, 0, 0, 0, 0, 0xAA, 10, 0, 0, 1,
    0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0]

// "Who has 10.0.0.1? Tell 10.0.0.2", as this host broadcasts it.
const WHO_HAS_PEER: [u8; 60] = [
    0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0x02, 0, 0, 0, 0, 0x01, 0x08, 0x06,
    0, 1, 0x08, 0, 6, 4, 0, 1,
    0x02, 0, 0, 0, 0, 0x01, 10, 0, 0, 2,
    0, 0, 0, 0, 0, 0, 10, 0, 0, 1,
    0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0]

#[test]
fn arp_request_is_answered() {
    let dev = device()
    net.init(MAC)
    net.set_addr(US, NETMASK, GW)
    dev.put(&WHO_HAS_US)
    net.service(dev, 0, 1).block()
    assert(dev.take(&mut F))
    assert(same(&F, &IS_AT_US))
    assert(quiet(dev))
}

#[test]
fn arp_request_for_another_host_is_not() {
    let dev = device()
    net.init(MAC)
    net.set_addr(US, NETMASK, GW)
    arp(&ALL, 1, PEER, &[0, 0, 0, 0, 0, 0], 0x0A00_0003)
    feed(dev, 0)
    assert(quiet(dev))
    // and nothing was learned from it: a datagram to the asker needs a request
    var u = net.udp(5000).unwrap()
    assert(u.try_send_to(PEER, 7777, "x").is_ok())
    tick(dev, 1)
    assert(dev.take(&mut F))
    assert(same(&F, &WHO_HAS_PEER))
}

#[test]
fn arp_resolves_then_sends() {
    let dev = device()
    net.init(MAC)
    net.set_addr(US, NETMASK, GW)
    var u = net.udp(5000).unwrap()
    assert(u.try_send_to(PEER, 7777, "x").is_ok())
    tick(dev, 0)
    assert(dev.take(&mut F))
    assert(same(&F, &WHO_HAS_PEER))
    assert(quiet(dev))          // the datagram waits
    // the peer's reply, to this station
    arp(&MAC, 2, PEER, &MAC, US)
    feed(dev, 5)
    assert(dev.take(&mut F))
    assert(ip_ok(17, PEER))
    assert(quiet(dev))
    // the next one needs no request
    assert(u.try_send_to(PEER, 7777, "y").is_ok())
    tick(dev, 6)
    assert(dev.take(&mut F))
    assert(ip_ok(17, PEER))
    assert(quiet(dev))
}

#[test]
fn arp_asks_three_times_then_gives_up() {
    let dev = device()
    net.init(MAC)
    net.set_addr(US, NETMASK, GW)
    var u = net.udp(5000).unwrap()
    assert(u.try_send_to(PEER, 7777, "x").is_ok())
    tick(dev, 0)
    assert(dev.take(&mut F))
    assert(same(&F, &WHO_HAS_PEER))
    tick(dev, 999)
    assert(quiet(dev))
    tick(dev, 1000)
    assert(dev.take(&mut F))
    assert(same(&F, &WHO_HAS_PEER))
    tick(dev, 2000)
    assert(dev.take(&mut F))
    assert(same(&F, &WHO_HAS_PEER))
    // no fourth, and the datagram is dropped: a late reply sends nothing
    tick(dev, 3000)
    assert(quiet(dev))
    assert(dev.sent == 3)
    arp(&MAC, 2, PEER, &MAC, US)
    feed(dev, 3001)
    assert(quiet(dev))
    // and the socket takes the next datagram
    assert(u.try_send_to(PEER, 7777, "y").is_ok())
}

#[test]
fn arp_asks_for_the_gateway_beyond_the_mask() {
    let dev = device()
    net.init(MAC)
    net.set_addr(US, NETMASK, GW)
    var u = net.udp(5000).unwrap()
    assert(u.try_send_to(0xC0A8_0505, 7777, "x").is_ok())    // 192.168.5.5
    tick(dev, 0)
    assert(dev.take(&mut F))
    assert(f16(12) == 0x0806 && f16(20) == 1)
    assert(f32(38) == GW)                                     // the target: 10.0.0.254
    // the gateway answers; the datagram goes to its station, addressed
    // to the host beyond it
    arp(&MAC, 2, GW, &MAC, US)
    feed(dev, 1)
    assert(dev.take(&mut F))
    assert(ip_ok(17, 0xC0A8_0505))
}

#[test]
fn arp_without_a_gateway_has_no_route() {
    let dev = device()
    net.init(MAC)
    net.set_addr(US, NETMASK, 0)
    var u = net.udp(5000).unwrap()
    assert(u.try_send_to(0xC0A8_0505, 7777, "x").is_ok())
    tick(dev, 0)
    assert(quiet(dev))                                   // dropped: nowhere to ask
    assert(u.try_send_to(PEER, 7777, "y").is_ok())            // the buffer is free again
}

#[test]
fn arp_cache_expires() {
    let dev = device()
    start(dev)                    // the peer is learned at 0
    var u = net.udp(5000).unwrap()
    tick(dev, 59_999)
    assert(u.try_send_to(PEER, 7777, "x").is_ok())
    tick(dev, 59_999)
    assert(dev.take(&mut F))
    assert(ip_ok(17, PEER))            // still believed, a moment before a minute
    tick(dev, 60_000)
    assert(u.try_send_to(PEER, 7777, "y").is_ok())
    tick(dev, 60_000)
    assert(dev.take(&mut F))
    assert(same(&F, &WHO_HAS_PEER))    // a minute on: asked again
    assert(quiet(dev))
}

#[test]
fn arp_entry_is_confirmed_by_traffic() {
    let dev = device()
    start(dev)
    var u = net.udp(5000).unwrap()
    // a datagram from the peer at 50 s confirms its entry
    udp(&MAC, PEER, 7777, US, 5000, "in")
    feed(dev, 50_000)
    tick(dev, 100_000)
    assert(u.try_send_to(PEER, 7777, "x").is_ok())
    tick(dev, 100_000)
    assert(dev.take(&mut F))
    assert(ip_ok(17, PEER))            // 50 s after the confirmation: no request
    tick(dev, 110_000)
    assert(u.try_send_to(PEER, 7777, "y").is_ok())
    tick(dev, 110_000)
    assert(dev.take(&mut F))
    assert(same(&F, &WHO_HAS_PEER))    // 60 s after it: asked again
}

#[test]
fn arp_cache_replaces_the_oldest() {
    let dev = device()
    net.init(MAC)
    net.set_addr(US, NETMASK, GW)
    // nine hosts ask for this one, a second apart: 10.0.0.10 … 10.0.0.18.
    // The cache has eight entries, so the first is replaced.
    var k: u32 = 0
    while k < 9 {
        arp(&ALL, 1, 0x0A00_000A + k, &[0, 0, 0, 0, 0, 0], US)
        feed(dev, k * 1000)
        assert(dev.take(&mut F))
        k += 1
    }
    var u = net.udp(5000).unwrap()
    assert(u.try_send_to(0x0A00_000B, 7777, "x").is_ok())     // the second: known
    tick(dev, 9000)
    assert(dev.take(&mut F))
    assert(f16(12) == 0x0800)
    assert(u.try_send_to(0x0A00_000A, 7777, "x").is_ok())     // the first: gone
    tick(dev, 9001)
    assert(dev.take(&mut F))
    assert(f16(12) == 0x0806 && f32(38) == 0x0A00_000A)
}
