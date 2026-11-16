// std.net's bytes on the wire (docs/net.md §2): big-endian fields read
// from a frame and appended to one, and the Internet checksum. A frame is
// built front to back in a `[u8; ..1514]`, the device's unit: destination,
// source, EtherType, then what the protocol appends; a field known only
// at the end (a checksum) is patched in place.

// Protocol numbers and EtherTypes.
const ETH_IP: u16 = 0x0800
const ETH_ARP: u16 = 0x0806
const P_ICMP: u8 = 1
const P_TCP: u8 = 6
const P_UDP: u8 = 17

// Where things are in a frame: the Ethernet header is 14 bytes, the IPv4
// header (no options, ever) 20 more.
const ETH_HDR: usize = 14
const IP_HDR: usize = 20
const L4: usize = 34

// The shortest frame a device is handed (without the FCS): shorter ones
// are padded with zeros.
const ETH_MIN: usize = 60

const BROADCAST: [u8; 6] = [0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF]

fn get16(b: &[u8], at: usize) -> u16 { ((b[at] as u16) << 8) | b[at + 1] as u16 }

fn get32(b: &[u8], at: usize) -> u32 {
    ((b[at] as u32) << 24) | ((b[at + 1] as u32) << 16) | ((b[at + 2] as u32) << 8) |
        b[at + 3] as u32
}

fn push16(out: &mut [u8; ..1514], v: u16) {
    out.push((v >> 8) as u8)
    out.push(v as u8)
}

fn push32(out: &mut [u8; ..1514], v: u32) {
    out.push((v >> 24) as u8)
    out.push((v >> 16) as u8)
    out.push((v >> 8) as u8)
    out.push(v as u8)
}

fn push_bytes(out: &mut [u8; ..1514], b: &[u8]) {
    for x in b { out.push(x) }
}

fn push_zeros(out: &mut [u8; ..1514], n: usize) {
    var i: usize = 0
    while i < n {
        out.push(0)
        i += 1
    }
}

fn set16(out: &mut [u8; ..1514], at: usize, v: u16) {
    out[at] = (v >> 8) as u8
    out[at + 1] = v as u8
}

// The Internet checksum (RFC 1071): the 16-bit one's complement of the
// one's complement sum of the data as big-endian 16-bit words, an odd
// last byte padded with a zero. sum_add adds b[lo..to) to a running
// 32-bit sum (at most 1500 bytes and a pseudo-header: it cannot wrap);
// sum_fold folds the carries in and complements.
fn sum_add(sum: u32, b: &[u8], lo: usize, to: usize) -> u32 {
    var s = sum
    var i = lo
    while i + 1 < to {
        s = s +% (((b[i] as u32) << 8) | b[i + 1] as u32)
        i += 2
    }
    if i < to {
        s = s +% ((b[i] as u32) << 8)
    }
    s
}

fn sum_fold(sum: u32) -> u16 {
    var s = sum
    while s > 0xFFFF {
        s = (s & 0xFFFF) + (s >> 16)
    }
    (s as u16) ^ 0xFFFF
}

// The sum of the pseudo-header TCP and UDP checksum with (RFC 9293
// §3.1, RFC 768): source, destination, protocol, and the length of the
// segment or datagram.
fn sum_pseudo(src: u32, dst: u32, proto: u8, len: usize) -> u32 {
    (src >> 16) +% (src & 0xFFFF) +% (dst >> 16) +% (dst & 0xFFFF) +% proto as u32 +% len as u32
}

// Starts a frame: the Ethernet header.
fn eth_begin(out: &mut [u8; ..1514], dst: &[u8], ethertype: u16) {
    out.clear()
    push_bytes(out, dst)
    push_bytes(out, &MAC)
    push16(out, ethertype)
}

// Ends a frame: padded to the shortest a device sends. Its length.
fn eth_end(out: &mut [u8; ..1514]) -> usize {
    while out.len() < ETH_MIN {
        out.push(0)
    }
    STATS.tx +%= 1
    out.len()
}

// Starts an IPv4 packet in a frame to the station dst_mac: the 20-byte
// header, complete, for `len` bytes of payload that follow. Never a
// fragment (DF is set), never an option, TTL 64.
fn ip_begin(out: &mut [u8; ..1514], dst_mac: &[u8], proto: u8, src: u32, dst: u32, len: usize) {
    eth_begin(out, dst_mac, ETH_IP)
    out.push(0x45)
    out.push(0)
    push16(out, (IP_HDR + len) as u16)
    IP_ID +%= 1
    push16(out, IP_ID)
    push16(out, 0x4000)
    out.push(64)
    out.push(proto)
    push16(out, 0)
    push32(out, src)
    push32(out, dst)
    let c = sum_fold(sum_add(0, out, ETH_HDR, L4))
    set16(out, ETH_HDR + 10, c)
}
