// mote: check
// Frames that lie (docs/net.md §10): six good frames — an ARP request, an
// ICMP echo request, a UDP datagram, a SYN with options, a data segment
// of an open connection, a DHCP offer — and of each every damaged copy
// this table of rules makes:
//
//   - cut short, at every length from nothing to one byte less than whole,
//     as it is and with the IPv4 total length saying the shorter length;
//   - every byte in turn set to 0x00, to 0xff, one more, its lowest bit
//     flipped and its highest bit flipped: so every length field (the IPv4
//     header length and total length, the UDP length, the TCP data offset,
//     each option's length, ARP's address lengths, DHCP's hardware length
//     and option lengths) says too little and too much, by one and by a
//     lot; each as it is, and with every checksum made right again, so
//     that the lie is believed as far as it can be.
//
// Whatever the stack makes of a frame, it must not trap, and it must not
// write where it should not (test/net/run.sh runs this built with
// --debug, the write hook on). Afterwards it must still answer. The
// counts logged are locked in test/net/expected/malformed.run.txt.
use fmt
use hal.{timer, uart}
use net
use std.test.net as mock

const MAC: [u8; 6] = [0x02, 0, 0, 0, 0, 0x01]
const PEER_MAC: [u8; 6] = [0x02, 0, 0, 0, 0, 0xAA]
const ALL: [u8; 6] = [0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF]
const US: u32 = 0x0A00_0002
const PEER: u32 = 0x0A00_0001
const LEASED: u32 = 0x0A00_0032
const NONE: [u8; 0] = []

static var DEVICE: mock.MockNet<4096> = mock.MockNet {
    rx: [0; 4096], rxq: mock.Queue { pos: 0, len: 0, frames: 0 },
    tx: [0; 4096], txq: mock.Queue { pos: 0, len: 0, frames: 0 },
    sent: 0, received: 0,
}

// GOOD: the frame being damaged. B: the damaged copy. F: what came back.
static var GOOD: [u8; ..1514] = []
static var B: [u8; ..1514] = []
static var F: [u8; ..1514] = []

// The time, a ms on with every frame; the frames fed.
static var NOW: u32 = 0
static var FED: u32 = 0

// The kind of frame in GOOD, and what remaking it needs.
static var KIND: u8 = 0
static var PORT: u16 = 40000
static var ISS: u32 = 0
static var XID: u32 = 0

fn ck(b: &[u8], lo: usize, hi: usize, init: u32) -> u16 {
    var s = init
    var i = lo
    while i < hi {
        s += if (i - lo) % 2 == 0 { (b[i] as u32) * 256 } else { b[i] as u32 }
        i += 1
    }
    while s >> 16 != 0 {
        s = (s & 0xFFFF) + (s >> 16)
    }
    0xFFFF - s as u16
}

fn g16(v: u16) {
    GOOD.push((v >> 8) as u8)
    GOOD.push((v & 0xFF) as u8)
}

fn g32(v: u32) {
    g16((v >> 16) as u16)
    g16((v & 0xFFFF) as u16)
}

fn gbytes(d: &[u8]) {
    for x in d { GOOD.push(x) }
}

fn gzeros(n: usize) {
    var i: usize = 0
    while i < n {
        GOOD.push(0)
        i += 1
    }
}

fn eth(to: &[u8], ty: u16) {
    GOOD.clear()
    gbytes(to)
    gbytes(&PEER_MAC)
    g16(ty)
}

fn ipv4(proto: u8, src: u32, dst: u32, len: usize) {
    gbytes(&[0x45, 0])
    g16((20 + len) as u16)
    gbytes(&[0x12, 0x34, 0, 0, 64, proto, 0, 0])
    g32(src)
    g32(dst)
}

fn tcp(dport: u16, seq: u32, ack: u32, fl: u8, opts: &[u8], data: &[u8]) {
    eth(&MAC, 0x0800)
    ipv4(6, PEER, US, 20 + opts.len() + data.len())
    g16(PORT)
    g16(dport)
    g32(seq)
    g32(ack)
    GOOD.push(((20 + opts.len()) * 4) as u8)
    GOOD.push(fl)
    g16(1000)
    g32(0)
    gbytes(opts)
    gbytes(data)
}

// Every checksum of the frame in B made right, as far as B's own fields
// say where they are: the IPv4 header's, and ICMP's, UDP's or TCP's over
// what the total length says, cut to the frame.
fn fix() {
    if B.len() < 34 || B[12] != 0x08 || B[13] != 0x00 {
        return
    }
    B[24] = 0
    B[25] = 0
    let c = ck(&B, 14, 34, 0)
    B[24] = (c >> 8) as u8
    B[25] = (c & 0xFF) as u8
    var end = 14 + (B[16] as usize) * 256 + B[17] as usize
    if end > B.len() { end = B.len() }
    if end < 34 { return }
    let len = (end - 34) as u32
    let pseudo = (B[26] as u32) * 256 + B[27] as u32 + (B[28] as u32) * 256 + B[29] as u32 +
        (B[30] as u32) * 256 + B[31] as u32 + (B[32] as u32) * 256 + B[33] as u32 + B[23] as u32 + len
    var at: usize = 0
    var init: u32 = pseudo
    if B[23] == 1 {
        at = 36
        init = 0
    } else if B[23] == 17 {
        at = 40
    } else if B[23] == 6 {
        at = 50
    }
    if at == 0 || at + 2 > end {
        return
    }
    B[at] = 0
    B[at + 1] = 0
    let d = ck(&B, 34, end, init)
    B[at] = (d >> 8) as u8
    B[at + 1] = (d & 0xFF) as u8
}

// The frame in B to the stack; what it answers is thrown away.
fn feed() {
    NOW += 1
    FED += 1
    DEVICE.put(&B)
    net.service(&mut DEVICE, NOW, 1).block()
    while DEVICE.take(&mut F) {}
}

fn feed_good() {
    B.clear()
    for x in &GOOD { B.push(x) }
    fix()
    feed()
}

// Makes GOOD, a good frame of KIND, and brings the stack to where that
// frame is one it would act on.
fn remake(l: &mut net.TcpListener) {
    // the first three are the same frame every time
    if KIND < 3 && GOOD.len() != 0 {
        return
    }
    if KIND == 0 {
        // who has 10.0.0.2? tell 10.0.0.1
        eth(&ALL, 0x0806)
        gbytes(&[0, 1, 0x08, 0, 6, 4, 0, 1])
        gbytes(&PEER_MAC)
        g32(PEER)
        gzeros(6)
        g32(US)
    } else if KIND == 1 {
        eth(&MAC, 0x0800)
        ipv4(1, PEER, US, 12)
        gbytes(&[8, 0, 0, 0, 0, 1, 0, 2, 0x70, 0x69, 0x6E, 0x67])
    } else if KIND == 2 {
        eth(&MAC, 0x0800)
        ipv4(17, PEER, US, 13)
        g16(7777)
        g16(5000)
        g16(13)
        g16(0)
        gbytes("hello")
    } else if KIND == 3 {
        // a SYN with what a host of today sends: MSS, SACK permitted,
        // timestamps, a no-operation, window scale
        PORT +%= 1
        if PORT < 40000 { PORT = 40000 }
        tcp(80, 1000, 0, 0x02, &[2, 4, 5, 0xB4, 4, 2, 8, 10, 0, 0, 0, 1, 0, 0, 0, 0, 1, 3, 3, 7], &NONE)
    } else if KIND == 4 {
        // a connection, opened and accepted by nobody, then eight bytes
        // of data for it. Whatever is left of the last one is cleared
        // away first: its listener stops, which resets it
        l.stop()
        NOW += 1
        net.service(&mut DEVICE, NOW, 0).block()
        while DEVICE.take(&mut F) {}
        l = net.listen(80, 4).unwrap()
        PORT +%= 1
        if PORT < 40000 { PORT = 40000 }
        tcp(80, 1000, 0, 0x02, &[2, 4, 5, 0xB4], &NONE)
        B.clear()
        for x in &GOOD { B.push(x) }
        fix()
        NOW += 1
        DEVICE.put(&B)
        net.service(&mut DEVICE, NOW, 1).block()
        if DEVICE.take(&mut F) && F.len() >= 54 {
            ISS = (F[38] as u32) * 0x100_0000 + (F[39] as u32) * 0x1_0000 + (F[40] as u32) * 256 +
                F[41] as u32
        }
        while DEVICE.take(&mut F) {}
        tcp(80, 1001, ISS +% 1, 0x10, &NONE, &NONE)
        B.clear()
        for x in &GOOD { B.push(x) }
        fix()
        NOW += 1
        DEVICE.put(&B)
        net.service(&mut DEVICE, NOW, 1).block()
        tcp(80, 1001, ISS +% 1, 0x18, &NONE, "payload!")
    } else {
        // the offer for the DHCP client's transaction. An offer that got
        // through leaves the client waiting for an ACK, so every 32nd
        // frame it starts over, and the frames meet both states
        if GOOD.len() != 0 && FED % 32 != 0 {
            return
        }
        net.dhcp()
        NOW += 1
        net.service(&mut DEVICE, NOW, 0).block()
        if DEVICE.take(&mut F) && F.len() >= 50 {
            XID = (F[46] as u32) * 0x100_0000 + (F[47] as u32) * 0x1_0000 + (F[48] as u32) * 256 +
                F[49] as u32
        }
        while DEVICE.take(&mut F) {}
        eth(&ALL, 0x0800)
        ipv4(17, PEER, 0xFFFF_FFFF, 8 + 240 + 34)
        g16(67)
        g16(68)
        g16(8 + 240 + 34)
        g16(0)
        gbytes(&[2, 1, 6, 0])
        g32(XID)
        gbytes(&[0, 0, 0x80, 0])
        g32(0)
        g32(LEASED)
        g32(PEER)
        g32(0)
        gbytes(&MAC)
        gzeros(10 + 64 + 128)
        g32(0x6382_5363)
        gbytes(&[53, 1, 2, 54, 4, 10, 0, 0, 1, 51, 4, 0, 0, 0x0E, 0x10, 1, 4, 255, 255, 255, 0])
        gbytes(&[3, 4, 10, 0, 0, 254, 6, 4, 10, 0, 0, 53, 255])
    }
}

// GOOD cut to n bytes; with `shorter`, its IPv4 total length says so.
fn cut(n: usize, shorter: bool) {
    B.clear()
    var i: usize = 0
    while i < n {
        B.push(GOOD[i])
        i += 1
    }
    if shorter && n >= 18 {
        let total = if n >= 14 { n - 14 } else { 0 }
        B[16] = (total >> 8) as u8
        B[17] = (total & 0xFF) as u8
    }
    if shorter { fix() }
    feed()
}

// GOOD with byte `at` set to v; with `fixed`, its checksums made right.
fn damage(at: usize, v: u8, fixed: bool) {
    B.clear()
    for x in &GOOD { B.push(x) }
    B[at] = v
    if fixed { fix() }
    feed()
}

// Every damaged copy of a good frame of kind k.
fn all_of(k: u8, l: &mut net.TcpListener) {
    KIND = k
    GOOD.clear()
    remake(l)
    let len = GOOD.len()
    var n: usize = 0
    while n < len {
        remake(l)
        cut(n, false)
        remake(l)
        cut(n, true)
        n += 1
    }
    var at: usize = 0
    while at < len {
        // BOOTP's server name and file name, 192 bytes nothing reads:
        // every sixteenth of them
        if k == 5 && at >= 86 && at < 278 && at % 16 != 0 {
            at += 1
            continue
        }
        var which: u8 = 0
        while which < 10 {
            remake(l)
            let b = GOOD[at]
            let v: u8 = match which / 2 {
                0 => 0x00,
                1 => 0xFF,
                2 => b +% 1,
                3 => b ^ 0x01,
                _ => b ^ 0x80,
            }
            damage(at, v, which % 2 == 1)
            which += 1
        }
        at += 1
    }
}

fn main() {
    var log = fmt.logger(uart.tx(GPIO0, baud = 115200))
    net.init(MAC)
    net.set_addr(US, 0xFFFF_FF00, 0)
    var l = net.listen(80, 4).unwrap()
    var u = net.udp(5000).unwrap()
    var data: [u8; 64] = [0; 64]
    var k: u8 = 0
    while k < 5 {
        all_of(k, &mut l)
        // what got through to the socket is taken off its queue
        while u.try_recv_from(&mut data).is_ok() {}
        log.info("kind {}: {} frames fed so far", k, FED)
        k += 1
    }
    // the DHCP client's answers, with no address
    all_of(5, &mut l)
    log.info("kind 5: {} frames fed so far", FED)

    // and the stack still answers: an echo, a handshake
    net.set_addr(US, 0xFFFF_FF00, 0)
    KIND = 1
    GOOD.clear()
    remake(&mut l)
    feed_good_keep()
    let echo = F.len() >= 42 && F[23] == 1 && F[34] == 0
    PORT = 50000
    tcp(80, 1000, 0, 0x02, &[2, 4, 5, 0xB4], &NONE)
    l.stop()
    NOW += 1
    net.service(&mut DEVICE, NOW, 0).block()
    while DEVICE.take(&mut F) {}
    l = net.listen(80, 4).unwrap()
    feed_good_keep()
    let syn_ack = F.len() >= 54 && F[23] == 6 && F[47] == 0x12
    let s = net.stats()
    log.info("echo answered {}, SYN answered {}", echo, syn_ack)
    log.info("in {} out {}", s.rx, s.tx)
    log.info("dropped: eth {} arp {} ip {} sum {}", s.drop_eth, s.drop_arp, s.drop_ip, s.drop_sum)
    log.info("dropped: icmp {} udp {} tcp {} syn {} dhcp {}", s.drop_icmp, s.drop_udp, s.drop_tcp,
        s.drop_syn, s.drop_dhcp)
    log.info("resets sent {}", s.resets)
    // the UART's last bytes, before main returns and the run ends
    timer.delay(5.ms())
    log.leak()
}

// GOOD, whole and right, to the stack; its first answer stays in F.
fn feed_good_keep() {
    B.clear()
    for x in &GOOD { B.push(x) }
    fix()
    NOW += 1
    FED += 1
    DEVICE.put(&B)
    net.service(&mut DEVICE, NOW, 1).block()
    if !DEVICE.take(&mut F) {
        F.clear()
    }
    var rest: [u8; ..1514] = []
    while DEVICE.take(&mut rest) {}
}
