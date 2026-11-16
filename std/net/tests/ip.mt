// IPv4 and ICMP echo (RFC 791, RFC 792; docs/net.md §6): the echo reply
// byte for byte, the header checksum, and every packet the host must not
// act on: a bad checksum, a fragment, options, another host's address.
use std.test
use std.test.net as mock
use net

// An echo request from 10.0.0.1: identifier 1, sequence 2, data "ping".
// The IPv4 header's words are 4500 0020 1234 0000 4001 (checksum) 0a00
// 0001 0a00 0002; their sum is ab58, so the checksum is 54a7. The ICMP
// message's words are 0800 (checksum) 0001 0002 7069 6e67, sum e6d3,
// checksum 192c.
const ECHO: [u8; 46] = [
    0x02, 0, 0, 0, 0, 0x01, 0x02, 0, 0, 0, 0, 0xAA, 0x08, 0x00,
    0x45, 0x00, 0x00, 0x20, 0x12, 0x34, 0x00, 0x00, 0x40, 0x01, 0x54, 0xA7,
    10, 0, 0, 1, 10, 0, 0, 2,
    0x08, 0x00, 0x19, 0x2C, 0x00, 0x01, 0x00, 0x02, 0x70, 0x69, 0x6E, 0x67]

// The reply: type 0, so the ICMP sum is ded3 and the checksum 212c. Its
// IPv4 header is the stack's first: identification 1, DF, TTL 64; the
// words 4500 0020 0001 4000 4001 (checksum) 0a00 0002 0a00 0001 sum to
// d925, checksum 26da. 46 bytes, padded to 60.
const ECHO_REPLY: [u8; 60] = [
    0x02, 0, 0, 0, 0, 0xAA, 0x02, 0, 0, 0, 0, 0x01, 0x08, 0x00,
    0x45, 0x00, 0x00, 0x20, 0x00, 0x01, 0x40, 0x00, 0x40, 0x01, 0x26, 0xDA,
    10, 0, 0, 2, 10, 0, 0, 1,
    0x00, 0x00, 0x21, 0x2C, 0x00, 0x01, 0x00, 0x02, 0x70, 0x69, 0x6E, 0x67,
    0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0]

// RFC 1071 §3's example: the bytes 00 01 f2 03 f4 f5 f6 f7 sum to ddf2
// (after the carry), so their checksum is 220d. The tests' own checksum
// is checked against it before it checks anything else.
#[test]
fn checksum_of_the_rfc_example() {
    assert(ck(&[0x00, 0x01, 0xF2, 0x03, 0xF4, 0xF5, 0xF6, 0xF7], 0, 8, 0) == 0x220D)
    // an odd byte is padded with a zero: 00 01 f2 is 0001 + f200
    assert(ck(&[0x00, 0x01, 0xF2], 0, 3, 0) == 0xFFFF - 0xF201)
    // and the builder's header is the literal one above
    echo()
    assert(same(&B, &ECHO))
}

// ECHO, from the builder.
fn echo() {
    eth(&MAC, &PEER_MAC, 0x0800)
    ipv4(1, PEER, US, 12)
    bbytes(&[0x08, 0x00, 0x19, 0x2C, 0x00, 0x01, 0x00, 0x02, 0x70, 0x69, 0x6E, 0x67])
}

#[test]
fn icmp_echo_is_answered() {
    let dev = device()
    net.init(MAC)
    net.set_addr(US, NETMASK, GW)
    dev.put(&ECHO)
    net.service(dev, 0, 1).block()
    assert(dev.take(&mut F))
    assert(same(&F, &ECHO_REPLY))
    assert(quiet(dev))
}

#[test]
fn icmp_echo_of_a_full_frame() {
    let dev = device()
    start(dev)
    // 1472 bytes of data: the largest packet a frame carries
    eth(&MAC, &PEER_MAC, 0x0800)
    ipv4(1, PEER, US, 1480)
    bbytes(&[0x08, 0x00, 0, 0, 0x00, 0x07, 0x00, 0x09])
    var i: u32 = 0
    while i < 1472 {
        B.push((i * 7 % 251) as u8)
        i += 1
    }
    bset16(36, ck(&B, 34, 1514, 0))
    feed(dev, 1)
    assert(dev.take(&mut F))
    assert(F.len() == 1514 && ip_ok(1, PEER) && f16(16) == 1500)
    assert(F[34] == 0 && ck(&F, 34, 1514, 0) == 0)
    assert(same(&F[38..1514], &B[38..1514]))
}

#[test]
fn icmp_echo_in_a_padded_frame() {
    let dev = device()
    start(dev)
    // the sender's device padded the 46 bytes to 60: what follows the
    // packet's total length is not the packet's
    echo()
    while B.len() < 60 { B.push(0xEE) }
    feed(dev, 1)
    assert(dev.take(&mut F))
    assert(same(&F, &ECHO_REPLY))
}

// The frame in B must be dropped without an answer.
fn dropped(dev: &mut mock.MockNet<DEV>) {
    let before = net.stats()
    feed(dev, 1)
    assert(quiet(dev))
    let after = net.stats()
    assert(after.rx == before.rx + 1 && after.tx == before.tx)
}

#[test]
fn ip_bad_header_checksum() {
    let dev = device()
    start(dev)
    echo()
    B[25] = 0xA6                 // 54a7 becomes 54a6
    dropped(dev)
    assert(net.stats().drop_sum == 1)
    echo()
    B[22] = 63                   // a TTL the checksum was not made for
    dropped(dev)
    assert(net.stats().drop_sum == 2)
}

#[test]
fn ip_fragments() {
    let dev = device()
    start(dev)
    echo()
    B[20] = 0x20                 // more fragments
    ipv4_fix()
    dropped(dev)
    echo()
    B[21] = 1                    // not the first fragment: offset 8
    ipv4_fix()
    dropped(dev)
    assert(net.stats().drop_ip == 2)
    echo()
    B[20] = 0x40                 // "don't fragment" is no fragment
    ipv4_fix()
    feed(dev, 1)
    assert(dev.take(&mut F))
    assert(ip_ok(1, PEER))
}

#[test]
fn ip_options() {
    let dev = device()
    start(dev)
    // a header of six words: a no-operation option three times and the
    // end of the list, then the same echo request
    eth(&MAC, &PEER_MAC, 0x0800)
    bbytes(&[0x46, 0x00, 0x00, 0x24, 0x12, 0x34, 0x00, 0x00, 0x40, 0x01, 0, 0])
    b32(PEER)
    b32(US)
    bbytes(&[1, 1, 1, 0])
    bbytes(&[0x08, 0x00, 0x19, 0x2C, 0x00, 0x01, 0x00, 0x02, 0x70, 0x69, 0x6E, 0x67])
    ipv4_fix()
    assert(ck(&B, 14, 38, 0) == 0)
    dropped(dev)
    assert(net.stats().drop_ip == 1)
}

#[test]
fn ip_wrong_destination() {
    let dev = device()
    start(dev)
    // to this station, for another host
    eth(&MAC, &PEER_MAC, 0x0800)
    ipv4(1, PEER, 0x0A00_0003, 12)
    bbytes(&[0x08, 0x00, 0x19, 0x2C, 0x00, 0x01, 0x00, 0x02, 0x70, 0x69, 0x6E, 0x67])
    dropped(dev)
    // an echo request to every host is not answered either
    eth(&ALL, &PEER_MAC, 0x0800)
    ipv4(1, PEER, 0xFFFF_FFFF, 12)
    bbytes(&[0x08, 0x00, 0x19, 0x2C, 0x00, 0x01, 0x00, 0x02, 0x70, 0x69, 0x6E, 0x67])
    dropped(dev)
    assert(net.stats().drop_ip == 2)
    // for this host, but to another station: not even looked at
    echo()
    B[5] = 0x02
    dropped(dev)
    assert(net.stats().drop_eth == 1)
}

#[test]
fn ip_bad_header() {
    let dev = device()
    start(dev)
    echo()
    B[14] = 0x65                 // version 6 in an IPv4 frame
    ipv4_fix()
    dropped(dev)
    echo()
    bset16(16, 200)              // a total length the frame does not have
    ipv4_fix()
    dropped(dev)
    echo()
    bset16(16, 19)               // a total length shorter than the header
    ipv4_fix()
    dropped(dev)
    assert(net.stats().drop_ip == 3)
    eth(&MAC, &PEER_MAC, 0x86DD) // an EtherType the stack has no use for
    bbytes(&[0x60, 0, 0, 0])
    dropped(dev)
    assert(net.stats().drop_eth == 1)
}

#[test]
fn icmp_rejects() {
    let dev = device()
    start(dev)
    echo()
    B[45] = 0x68                 // "pinh": the checksum does not hold
    dropped(dev)
    assert(net.stats().drop_sum == 1)
    // an echo reply nobody asked for (type 0, checksum 212c)
    echo()
    B[34] = 0
    B[36] = 0x21
    dropped(dev)
    assert(net.stats().drop_icmp == 1)
    // a protocol the stack does not speak (2: IGMP)
    echo()
    B[23] = 2
    ipv4_fix()
    dropped(dev)
    assert(net.stats().drop_ip == 1)
}
