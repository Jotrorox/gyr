// The DHCP client (RFC 2131; docs/net.md §9): DISCOVER, OFFER, REQUEST,
// ACK byte by byte, the retransmissions, renewing at T1 and rebinding at
// T2, the lease running out, a NAK, and answers that are not this
// client's.
//
// The server is 10.0.0.1 (the peer's station). It offers 10.0.0.50/24
// with the router 10.0.0.254 and the name server 10.0.0.53, for 3600 s:
// T1 is half of that, 1800 s, and T2 seven eighths, 3150 s (§4.4.5).
use std.test
use std.test.net as mock
use net

const LEASED: u32 = 0x0A00_0032
const NAMES: u32 = 0x0A00_0035

// Message types (RFC 2132 §9.6).
const DISCOVER: u8 = 1
const OFFER: u8 = 2
const REQUEST: u8 = 3
const DHCPACK: u8 = 5
const DHCPNAK: u8 = 6

// Where the BOOTP message is in a frame, and its options (after 236
// bytes of header and the 4 of the magic cookie).
const BOOTP: usize = 42
const OPTIONS: usize = 282

// A server's answer of type `kind` to transaction xid, in a frame to the
// station `to` and the address dst: the fixed header of RFC 2131 §2 with
// op 2 (BOOTREPLY), then the options.
fn dhcp_from(to: &[u8], dst: u32, kind: u8, xid: u32, lease: u32) {
    let len: usize = 240 + 34
    eth(to, &PEER_MAC, 0x0800)
    ipv4(17, PEER, dst, 8 + len)
    b16(67)
    b16(68)
    b16((8 + len) as u16)
    b16(0)
    bbytes(&[2, 1, 6, 0])
    b32(xid)
    b16(0)
    b16(0x8000)
    b32(0)                // ciaddr
    b32(LEASED)           // yiaddr
    b32(PEER)             // siaddr
    b32(0)                // giaddr
    bbytes(&MAC)          // chaddr, 16 bytes
    var i: usize = 0
    while i < 10 + 64 + 128 {
        B.push(0)
        i += 1
    }
    b32(0x6382_5363)
    bbytes(&[53, 1, kind])
    bbytes(&[54, 4])
    b32(PEER)
    bbytes(&[51, 4])
    b32(lease)
    bbytes(&[1, 4])
    b32(NETMASK)
    bbytes(&[3, 4])
    b32(GW)
    bbytes(&[6, 4])
    b32(NAMES)
    B.push(255)
    bset16(40, ck(&B, 34, B.len(), pseudo(PEER, dst, 17, 8 + len)))
}

// The next frame the stack sent must be a DHCP message of type `kind`:
// from port 68 to port 67, 300 bytes of BOOTP whose fixed part is the
// client's (RFC 2131 §2, table 5), from src to dst, in a frame to `to`.
fn sent_dhcp(dev: &mut mock.MockNet<DEV>, to: &[u8], src: u32, dst: u32, kind: u8) {
    assert(dev.take(&mut F))
    assert(F.len() == 14 + 20 + 8 + 300)
    assert(same(&F[0..6], to) && same(&F[6..12], &MAC) && f16(12) == 0x0800)
    assert(F[14] == 0x45 && f16(16) == 328 && F[23] == 17 && ck(&F, 14, 34, 0) == 0)
    assert(f32(26) == src && f32(30) == dst)
    assert(f16(34) == 68 && f16(36) == 67 && f16(38) == 308)
    assert(ck(&F, 34, 342, pseudo(src, dst, 17, 308)) == 0)
    // op 1 (BOOTREQUEST), Ethernet, 6-byte addresses, no hops
    assert(F[BOOTP] == 1 && F[BOOTP + 1] == 1 && F[BOOTP + 2] == 6 && F[BOOTP + 3] == 0)
    // secs 0; the broadcast flag exactly when the client has no address;
    // ciaddr the client's address when it has one
    assert(f16(BOOTP + 8) == 0)
    assert(f16(BOOTP + 10) == if src == 0 { 0x8000 } else { 0 })
    assert(f32(BOOTP + 12) == src)
    // yiaddr, siaddr, giaddr zero; chaddr this station; sname and file empty
    assert(f32(BOOTP + 16) == 0 && f32(BOOTP + 20) == 0 && f32(BOOTP + 24) == 0)
    assert(same(&F[BOOTP + 28..BOOTP + 34], &MAC))
    var i = BOOTP + 34
    while i < BOOTP + 236 {
        assert(F[i] == 0)
        i += 1
    }
    assert(f32(BOOTP + 236) == 0x6382_5363)
    // the first option is the message type
    assert(F[OPTIONS] == 53 && F[OPTIONS + 1] == 1 && F[OPTIONS + 2] == kind)
}

// The transaction of the message in F.
fn xid() -> u32 { f32(BOOTP + 4) }

// The options after the message type must be exactly `rest`, then the
// end option, then padding.
fn options_are(rest: &[u8]) {
    assert(same(&F[OPTIONS + 3..OPTIONS + 3 + rest.len()], rest))
    assert(F[OPTIONS + 3 + rest.len()] == 255)
    var i = OPTIONS + 4 + rest.len()
    while i < F.len() {
        assert(F[i] == 0)
        i += 1
    }
}

// The lease, taken at time 0: the client is BOUND.
fn bound(dev: &mut mock.MockNet<DEV>) {
    net.init(MAC)
    net.dhcp()
    tick(dev, 0)
    sent_dhcp(dev, &ALL, 0, 0xFFFF_FFFF, DISCOVER)
    let x = xid()
    dhcp_from(&ALL, 0xFFFF_FFFF, OFFER, x, 3600)
    feed(dev, 0)
    sent_dhcp(dev, &ALL, 0, 0xFFFF_FFFF, REQUEST)
    dhcp_from(&ALL, 0xFFFF_FFFF, DHCPACK, x, 3600)
    feed(dev, 0)
    assert(net.addr() == LEASED && quiet(dev))
}

#[test]
fn dhcp_discover_offer_request_ack() {
    let dev = device()
    net.init(MAC)
    net.dhcp()
    assert(net.addr() == 0)
    tick(dev, 0)
    // DISCOVER, to everyone from 0.0.0.0: the parameter request list
    // (option 55) asks for the mask (1), a router (3) and a name server (6)
    sent_dhcp(dev, &ALL, 0, 0xFFFF_FFFF, DISCOVER)
    options_are(&[55, 3, 1, 3, 6])
    let x = xid()
    assert(quiet(dev))
    dhcp_from(&ALL, 0xFFFF_FFFF, OFFER, x, 3600)
    feed(dev, 10)
    assert(net.addr() == 0)                       // an offer is not a lease
    // REQUEST, still to everyone (the other servers learn the choice):
    // the same transaction, the offered address (option 50) and the
    // server's identifier (54)
    sent_dhcp(dev, &ALL, 0, 0xFFFF_FFFF, REQUEST)
    assert(xid() == x)
    options_are(&[50, 4, 10, 0, 0, 50, 54, 4, 10, 0, 0, 1, 55, 3, 1, 3, 6])
    assert(quiet(dev))
    dhcp_from(&ALL, 0xFFFF_FFFF, DHCPACK, x, 3600)
    feed(dev, 20)
    assert(quiet(dev))
    assert(net.addr() == LEASED && net.mask() == NETMASK && net.gateway() == GW)
    assert(net.dns() == NAMES && net.lease() == 3600)
    // the address works: an ARP request for it is answered
    arp(&ALL, 1, PEER, &[0, 0, 0, 0, 0, 0], LEASED)
    feed(dev, 30)
    assert(dev.take(&mut F))
    assert(f16(12) == 0x0806 && f16(20) == 2 && f32(28) == LEASED)
}

#[test]
fn dhcp_answer_sent_to_the_offered_address() {
    let dev = device()
    net.init(MAC)
    net.dhcp()
    tick(dev, 0)
    sent_dhcp(dev, &ALL, 0, 0xFFFF_FFFF, DISCOVER)
    let x = xid()
    // a server that ignores the broadcast flag: to this station, at the
    // address the host does not have yet
    dhcp_from(&MAC, LEASED, OFFER, x, 3600)
    feed(dev, 10)
    sent_dhcp(dev, &ALL, 0, 0xFFFF_FFFF, REQUEST)
    dhcp_from(&MAC, LEASED, DHCPACK, x, 3600)
    feed(dev, 20)
    assert(net.addr() == LEASED)
}

#[test]
fn dhcp_discover_is_retransmitted() {
    let dev = device()
    net.init(MAC)
    net.dhcp()
    tick(dev, 0)
    sent_dhcp(dev, &ALL, 0, 0xFFFF_FFFF, DISCOVER)
    let x = xid()
    // after 4 s, then 8 s later, then 16 s later (RFC 2131 §4.1), the
    // same transaction
    tick(dev, 3999)
    assert(quiet(dev))
    tick(dev, 4000)
    sent_dhcp(dev, &ALL, 0, 0xFFFF_FFFF, DISCOVER)
    assert(xid() == x)
    tick(dev, 11_999)
    assert(quiet(dev))
    tick(dev, 12_000)
    sent_dhcp(dev, &ALL, 0, 0xFFFF_FFFF, DISCOVER)
    tick(dev, 27_999)
    assert(quiet(dev))
    tick(dev, 28_000)
    sent_dhcp(dev, &ALL, 0, 0xFFFF_FFFF, DISCOVER)
    assert(xid() == x)
}

#[test]
fn dhcp_request_unanswered_starts_over() {
    let dev = device()
    net.init(MAC)
    net.dhcp()
    tick(dev, 0)
    sent_dhcp(dev, &ALL, 0, 0xFFFF_FFFF, DISCOVER)
    let x = xid()
    dhcp_from(&ALL, 0xFFFF_FFFF, OFFER, x, 3600)
    feed(dev, 0)
    sent_dhcp(dev, &ALL, 0, 0xFFFF_FFFF, REQUEST)
    // the REQUEST four times in all: at 0, 4, 12 and 28 s
    tick(dev, 4000)
    sent_dhcp(dev, &ALL, 0, 0xFFFF_FFFF, REQUEST)
    tick(dev, 12_000)
    sent_dhcp(dev, &ALL, 0, 0xFFFF_FFFF, REQUEST)
    tick(dev, 28_000)
    sent_dhcp(dev, &ALL, 0, 0xFFFF_FFFF, REQUEST)
    assert(xid() == x)
    // then a new DISCOVER, a new transaction
    tick(dev, 59_999)
    assert(quiet(dev))
    tick(dev, 60_000)
    sent_dhcp(dev, &ALL, 0, 0xFFFF_FFFF, DISCOVER)
    assert(xid() != x)
}

#[test]
fn dhcp_nak_starts_over() {
    let dev = device()
    net.init(MAC)
    net.dhcp()
    tick(dev, 0)
    sent_dhcp(dev, &ALL, 0, 0xFFFF_FFFF, DISCOVER)
    let x = xid()
    dhcp_from(&ALL, 0xFFFF_FFFF, OFFER, x, 3600)
    feed(dev, 0)
    sent_dhcp(dev, &ALL, 0, 0xFFFF_FFFF, REQUEST)
    dhcp_from(&ALL, 0xFFFF_FFFF, DHCPNAK, x, 3600)
    feed(dev, 10)
    assert(net.addr() == 0)
    sent_dhcp(dev, &ALL, 0, 0xFFFF_FFFF, DISCOVER)
    assert(xid() != x)
}

#[test]
fn dhcp_answers_that_are_not_this_clients() {
    let dev = device()
    net.init(MAC)
    net.dhcp()
    tick(dev, 0)
    sent_dhcp(dev, &ALL, 0, 0xFFFF_FFFF, DISCOVER)
    let x = xid()
    // another transaction
    dhcp_from(&ALL, 0xFFFF_FFFF, OFFER, x +% 1, 3600)
    feed(dev, 10)
    // another client's hardware address
    dhcp_from(&ALL, 0xFFFF_FFFF, OFFER, x, 3600)
    B[BOOTP + 33] = 0x77
    bset16(40, 0)
    feed(dev, 10)
    // a request, not a reply
    dhcp_from(&ALL, 0xFFFF_FFFF, OFFER, x, 3600)
    B[BOOTP] = 1
    bset16(40, 0)
    feed(dev, 10)
    // an ACK while only an OFFER can come
    dhcp_from(&ALL, 0xFFFF_FFFF, DHCPACK, x, 3600)
    feed(dev, 10)
    // not the magic cookie
    dhcp_from(&ALL, 0xFFFF_FFFF, OFFER, x, 3600)
    B[BOOTP + 236] = 0x64
    bset16(40, 0)
    feed(dev, 10)
    assert(quiet(dev) && net.addr() == 0)
    assert(net.stats().drop_dhcp == 5)
    // and port 68 is the client's while it runs
    assert(net.udp(68).err() == Some(net.Error.InUse))
}

#[test]
fn dhcp_renews_at_t1() {
    let dev = device()
    bound(dev)
    tick(dev, 1_799_999)
    assert(quiet(dev))
    // T1, 1800 s: RENEWING. The REQUEST goes to the server alone, whose
    // station is asked for first
    tick(dev, 1_800_000)
    assert(dev.take(&mut F))
    assert(f16(12) == 0x0806 && f16(20) == 1 && f32(38) == PEER && f32(28) == LEASED)
    assert(quiet(dev))
    arp(&MAC, 2, PEER, &MAC, LEASED)
    feed(dev, 1_800_010)
    // from the leased address (ciaddr), with neither the requested
    // address nor the server identifier (RFC 2131 §4.3.2), not broadcast
    sent_dhcp(dev, &PEER_MAC, LEASED, PEER, REQUEST)
    options_are(&[55, 3, 1, 3, 6])
    let x = xid()
    assert(quiet(dev))
    // the ACK, to the client's address: a new lease from now
    dhcp_from(&MAC, LEASED, DHCPACK, x, 7200)
    feed(dev, 1_800_500)
    assert(net.addr() == LEASED && net.lease() == 7200)
    // so the next renewal is 3600 s later
    tick(dev, 5_400_499)
    assert(quiet(dev))
    tick(dev, 5_400_500)
    assert(dev.pending() > 0)
}

#[test]
fn dhcp_renewal_goes_again_then_rebinds() {
    let dev = device()
    bound(dev)
    tick(dev, 1_800_000)
    assert(dev.take(&mut F))                      // the ARP request
    arp(&MAC, 2, PEER, &MAC, LEASED)
    feed(dev, 1_800_000)
    sent_dhcp(dev, &PEER_MAC, LEASED, PEER, REQUEST)
    // unanswered: again after half the 1350 s left until T2 (§4.4.5), at
    // 2475 s. The server's station has to be asked for again by then; it
    // does not answer, so after 3.5 s the REQUEST goes to every station
    tick(dev, 2_474_999)
    assert(quiet(dev))
    tick(dev, 2_475_000)
    assert(dev.take(&mut F))
    assert(f16(12) == 0x0806)
    tick(dev, 2_476_000)
    tick(dev, 2_477_000)
    while dev.take(&mut F) { assert(f16(12) == 0x0806) }
    tick(dev, 2_478_500)
    sent_dhcp(dev, &ALL, LEASED, 0xFFFF_FFFF, REQUEST)
    // T2, 3150 s: REBINDING, the REQUEST to every server, still from the
    // leased address
    while dev.take(&mut F) {}
    tick(dev, 3_149_999)
    while dev.take(&mut F) { assert(f16(12) == 0x0806 || f16(36) == 67) }
    tick(dev, 3_150_000)
    sent_dhcp(dev, &ALL, LEASED, 0xFFFF_FFFF, REQUEST)
    let x = xid()
    assert(net.addr() == LEASED)
    // any server's ACK binds again
    dhcp_from(&ALL, 0xFFFF_FFFF, DHCPACK, x, 3600)
    feed(dev, 3_150_100)
    assert(net.lease() == 3600)
}

#[test]
fn dhcp_lease_runs_out() {
    let dev = device()
    bound(dev)
    // nobody answers until the 3600 s are over
    tick(dev, 1_800_000)
    tick(dev, 3_150_000)
    tick(dev, 3_599_999)
    assert(net.addr() == LEASED && net.lease() == 1)
    while dev.take(&mut F) {}
    // the address is given up, and the client starts over
    tick(dev, 3_600_000)
    assert(net.addr() == 0 && net.lease() == 0)
    sent_dhcp(dev, &ALL, 0, 0xFFFF_FFFF, DISCOVER)
}
