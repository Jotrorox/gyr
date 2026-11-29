// What the tests of std.net share: the two stations, a builder for the
// frames a peer sends, and readers for the frames the stack sent. The
// builder and the checksum here are the tests' own, written from the
// RFCs' header layouts (RFC 791 §3.1, RFC 9293 §3.1, RFC 768, RFC 792)
// and RFC 1071, and share no code with the stack: a frame the stack
// accepts was made here, and a frame the stack made is checked here.
use std.test
use std.test.net as mock
use net

// This host: 10.0.0.2/24 at 02:00:00:00:00:01, its gateway 10.0.0.254.
const MAC: [u8; 6] = [0x02, 0, 0, 0, 0, 0x01]
const US: u32 = 0x0A00_0002
const NETMASK: u32 = 0xFFFF_FF00
const GW: u32 = 0x0A00_00FE

// The peer: 10.0.0.1 at 02:00:00:00:00:aa.
const PEER_MAC: [u8; 6] = [0x02, 0, 0, 0, 0, 0xAA]
const PEER: u32 = 0x0A00_0001

const ALL: [u8; 6] = [0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF]

// TCP flags.
const FIN: u8 = 0x01
const SYN: u8 = 0x02
const RST: u8 = 0x04
const PSH: u8 = 0x08
const ACK: u8 = 0x10

// The mock's bytes each way.
const DEV: usize = 8192

// The device the stack is given: one for all tests (each test is a run
// of its own), a static, since 16 KB is too much for a test's frame.
static var NETDEV: mock.MockNet<DEV> = mock.MockNet {
    rx: [0; DEV], rxq: mock.Queue { pos: 0, len: 0, frames: 0 },
    tx: [0; DEV], txq: mock.Queue { pos: 0, len: 0, frames: 0 },
    sent: 0, received: 0,
}

fn device() -> &mut mock.MockNet<DEV> { &mut NETDEV }

// B: the frame being built for the stack. F: the frame last taken from it.
static var B: [u8; ..1514] = []
static var F: [u8; ..1514] = []

// RFC 1071 §1: "adjacent octets to be checksummed are paired to form
// 16-bit integers, and the 1's complement sum of these 16-bit integers
// is formed"; the checksum is its complement. Here the high and the low
// octets are summed apart, then joined and folded. b[lo..hi), on top of
// `init` (a pseudo-header's sum).
fn ck(b: &[u8], lo: usize, hi: usize, init: u32) -> u16 {
    var highs: u32 = 0
    var lows: u32 = 0
    var i = lo
    while i < hi {
        if (i - lo) % 2 == 0 { highs += b[i] as u32 } else { lows += b[i] as u32 }
        i += 1
    }
    var s = init + highs * 256 + lows
    while s >> 16 != 0 {
        s = (s & 0xFFFF) + (s >> 16)
    }
    0xFFFF - s as u16
}

// The pseudo-header of TCP and UDP: both addresses, the protocol, the length.
fn pseudo(src: u32, dst: u32, proto: u8, len: usize) -> u32 {
    (src >> 16) + (src & 0xFFFF) + (dst >> 16) + (dst & 0xFFFF) + proto as u32 + len as u32
}

fn b16(v: u16) {
    B.push((v >> 8) as u8)
    B.push((v & 0xFF) as u8)
}

fn b32(v: u32) {
    b16((v >> 16) as u16)
    b16((v & 0xFFFF) as u16)
}

fn bset16(at: usize, v: u16) {
    B[at] = (v >> 8) as u8
    B[at + 1] = (v & 0xFF) as u8
}

fn bbytes(d: &[u8]) {
    for x in d { B.push(x) }
}

// An Ethernet header.
fn eth(dst: &[u8], src: &[u8], ty: u16) {
    B.clear()
    bbytes(dst)
    bbytes(src)
    b16(ty)
}

// An IPv4 header without options after it (RFC 791 §3.1): identification
// 0x1234, no flags, TTL 64, the header checksum in place.
fn ipv4(proto: u8, src: u32, dst: u32, len: usize) {
    let at = B.len()
    B.push(0x45)
    B.push(0)
    b16((20 + len) as u16)
    b16(0x1234)
    b16(0)
    B.push(64)
    B.push(proto)
    b16(0)
    b32(src)
    b32(dst)
    bset16(at + 10, ck(&B, at, at + 20, 0))
}

// The header checksum of the IPv4 header at 14 again, after a test
// changed a field.
fn ipv4_fix() {
    bset16(24, 0)
    bset16(24, ck(&B, 14, 14 + ((B[14] & 15) as usize) * 4, 0))
}

// A TCP segment from the peer to this host (RFC 9293 §3.1), whole, in B.
// mss: the option on a SYN, 0 for none.
fn tcp_from(src: u32, sport: u16, dport: u16, seq: u32, ack: u32, fl: u8, wnd: u16, mss: u16,
    data: &[u8]) {
    let hl: usize = if mss != 0 { 24 } else { 20 }
    eth(&MAC, &PEER_MAC, 0x0800)
    ipv4(6, src, US, hl + data.len())
    b16(sport)
    b16(dport)
    b32(seq)
    b32(ack)
    B.push((hl * 4) as u8)
    B.push(fl)
    b16(wnd)
    b16(0)
    b16(0)
    if mss != 0 {
        B.push(2)
        B.push(4)
        b16(mss)
    }
    bbytes(data)
    bset16(50, ck(&B, 34, B.len(), pseudo(src, US, 6, hl + data.len())))
}

fn tcp(sport: u16, dport: u16, seq: u32, ack: u32, fl: u8, wnd: u16, data: &[u8]) {
    tcp_from(PEER, sport, dport, seq, ack, fl, wnd, 0, data)
}

// A UDP datagram (RFC 768) from src:sport at PEER_MAC to dst:dport, in a
// frame to the station `to`.
fn udp(to: &[u8], src: u32, sport: u16, dst: u32, dport: u16, data: &[u8]) {
    eth(to, &PEER_MAC, 0x0800)
    ipv4(17, src, dst, 8 + data.len())
    b16(sport)
    b16(dport)
    b16((8 + data.len()) as u16)
    b16(0)
    bbytes(data)
    bset16(40, ck(&B, 34, B.len(), pseudo(src, dst, 17, 8 + data.len())))
}

// An ARP packet (RFC 826) from the peer.
fn arp(to: &[u8], op: u16, spa: u32, tha: &[u8], tpa: u32) {
    eth(to, &PEER_MAC, 0x0806)
    b16(1)
    b16(0x0800)
    B.push(6)
    B.push(4)
    b16(op)
    bbytes(&PEER_MAC)
    b32(spa)
    bbytes(tha)
    b32(tpa)
}

// ---- the stack under test -----------------------------------------------------

// The host configured, with the peer's station in its ARP cache (the
// peer's ARP request, answered at time 0, and the answer thrown away).
fn start(dev: &mut mock.MockNet<DEV>) {
    net.init(MAC)
    net.set_addr(US, NETMASK, GW)
    arp(&ALL, 1, PEER, &[0, 0, 0, 0, 0, 0], US)
    feed(dev, 0)
    assert(dev.take(&mut F))
    assert(dev.pending() == 0)
}

// The frame in B to the stack at `now`; what it sends is in the mock.
fn feed(dev: &mut mock.MockNet<DEV>, now: u32) {
    dev.put(&B)
    net.service(dev, now, 1).block()
}

// The stack's timers and output at `now`, no frame in.
fn tick(dev: &mut mock.MockNet<DEV>, now: u32) {
    net.service(dev, now, 0).block()
}

// ---- the frames it sent -------------------------------------------------------

fn f16(at: usize) -> u16 { (F[at] as u16) * 256 + F[at + 1] as u16 }

fn f32(at: usize) -> u32 { (f16(at) as u32) * 65536 + f16(at + 2) as u32 }

fn same(a: &[u8], b: &[u8]) -> bool {
    if a.len() != b.len() { return false }
    var i: usize = 0
    while i < a.len() {
        if a[i] != b[i] { return false }
        i += 1
    }
    true
}

// Whether F is an IPv4 packet of this host as the stack must make it:
// to the peer's station from this one, a header of five words whose
// checksum holds, not a fragment, TTL 64, from this host's address.
fn ip_ok(proto: u8, dst: u32) -> bool {
    F.len() >= 60 && same(&F[0..6], &PEER_MAC) && same(&F[6..12], &MAC) && f16(12) == 0x0800 &&
        F[14] == 0x45 && f16(16) as usize + 14 <= F.len() && f16(20) & 0x3FFF == 0 &&
        F[22] == 64 && F[23] == proto && ck(&F, 14, 34, 0) == 0 && f32(26) == US &&
        f32(30) == dst
}

// The next frame the stack sent, which must be a TCP segment to the peer
// with a checksum that holds.
fn sent_tcp(dev: &mut mock.MockNet<DEV>) {
    assert(dev.take(&mut F))
    assert(ip_ok(6, PEER))
    let len = f16(16) as usize - 20
    assert(ck(&F, 34, 34 + len, pseudo(US, PEER, 6, len)) == 0)
}

// The fields of the segment in F.
fn t_sport() -> u16 { f16(34) }

fn t_dport() -> u16 { f16(36) }

fn t_seq() -> u32 { f32(38) }

fn t_ack() -> u32 { f32(42) }

fn t_flags() -> u8 { F[47] }

fn t_wnd() -> u16 { f16(48) }

fn t_hlen() -> usize { ((F[46] >> 4) as usize) * 4 }

fn t_len() -> usize { f16(16) as usize - 20 - t_hlen() }

// Whether the segment's data is d.
fn t_data(d: &[u8]) -> bool { same(&F[34 + t_hlen()..34 + t_hlen() + t_len()], d) }

// Nothing more was sent.
fn quiet(dev: &mut mock.MockNet<DEV>) -> bool { dev.pending() == 0 }
