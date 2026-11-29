// UDP (RFC 768). docs/net.md §7. A socket is a port and a queue of the
// datagrams that came for it; sending goes through one buffer the task
// empties, so a datagram waits there for the ARP answer it may need.

use exec.event
use net.mem

struct UdpSock {
    port: u16,       // 0: free
    len: usize,      // bytes queued: per datagram 8 of header, then its data
    rw: u32,         // tasks waiting to receive
}

static var SOCKS: [UdpSock; mem.SOCKETS] = [UdpSock { port: 0, len: 0, rw: 0 }; mem.SOCKETS]
static var UQ: [u8; mem.SOCKETS * mem.UDP] = [0; mem.SOCKETS * mem.UDP]

// The datagram to send, if UTX_FULL: given up when its station has not
// answered by UTX_AT.
static var UTX: [u8; mem.UDP] = [0; mem.UDP]
static var UTX_FULL: bool = false
static var UTX_LEN: usize = 0
static var UTX_DST: u32 = 0
static var UTX_SPORT: u16 = 0
static var UTX_DPORT: u16 = 0
static var UTX_AT: u32 = 0
static var UTX_NEW: bool = false
static var UTXW: u32 = 0

// How long a datagram waits for its station's address.
const UDP_HOLD: u32 = 3_000

// A UDP socket. It is not affine: a socket is opened for the program's
// life, and one that is dropped only keeps its port; unbind() gives the
// port back.
pub struct Udp {
    i: u8,
}

// Where a datagram came from, and the bytes of it copied out.
pub struct From {
    pub addr: u32,
    pub port: u16,
    pub len: usize,
}

fn port_in_use(port: u16) -> bool {
    var i: usize = 0
    while i < mem.SOCKETS {
        if SOCKS[i].port == port { return true }
        i += 1
    }
    false
}

// A socket on `port`; 0 picks a free one above 49151.
pub fn udp(port: u16) -> Result<Udp, Error> {
    var p = port
    if p == 0 {
        p = 49152 + (random() & 0x3FFF) as u16
        while port_in_use(p) {
            p = 49152 + (random() & 0x3FFF) as u16
        }
    } else if port_in_use(p) || (p == 68 && DHCP.state != D_OFF) {
        return Err(Error.InUse)
    }
    var i: usize = 0
    while i < mem.SOCKETS {
        if SOCKS[i].port == 0 {
            SOCKS[i] = UdpSock { port: p, len: 0, rw: 0 }
            return Ok(Udp { i: i as u8 })
        }
        i += 1
    }
    Err(Error.NoSlots)
}

// The socket's port.
pub fn port(u: &Udp) -> u16 { SOCKS[u.i as usize].port }

// Gives the port back; what is queued for it is dropped. The handle, and
// any copy of it, must not be used after.
pub fn unbind(u: Udp) {
    let i = u.i
    let w = SOCKS[i as usize].rw
    SOCKS[i as usize] = UdpSock { port: 0, len: 0, rw: 0 }
    event.wake_set(w)
}

// Hands a datagram of data to the stack for addr:port, or says why not:
// Again while the datagram before it is still to be sent.
pub fn try_send_to(u: &mut Udp, addr: u32, port: u16, data: &[u8]) -> Result<(), Error> {
    if data.len() > mem.UDP {
        return Err(Error.TooLong)
    }
    if UTX_FULL {
        return Err(Error.Again)
    }
    var i: usize = 0
    while i < data.len() {
        UTX[i] = data[i]
        i += 1
    }
    UTX_LEN = data.len()
    UTX_DST = addr
    UTX_SPORT = SOCKS[u.i as usize].port
    UTX_DPORT = port
    UTX_NEW = true          // the task stamps it: its clock is the one that counts
    UTX_FULL = true
    kick()
    Ok(())
}

// Sends data from the caller's buffer as one datagram to addr:port,
// waiting for the stack to take it. A datagram whose destination cannot
// be reached is dropped, as on any network.
pub async fn send_to(u: &mut Udp, addr: u32, port: u16, data: &[u8]) -> Result<(), Error> {
    loop {
        UTXW = UTXW | event.me()
        match try_send_to(u, addr, port, data) {
            Err(Error.Again) => {}
            r => return r,
        }
        await event.pending()
    }
}

// The next datagram queued, its data copied into buf (what does not fit
// is cut off; len is what was copied), or Again.
pub fn try_recv_from(u: &mut Udp, buf: &mut [u8]) -> Result<From, Error> {
    let s = &mut SOCKS[u.i as usize]
    if s.len == 0 {
        return Err(Error.Again)
    }
    let q = &mut UQ[u.i as usize * mem.UDP..(u.i as usize + 1) * mem.UDP]
    let n = get16(q, 6) as usize
    let d = From { addr: get32(q, 0), port: get16(q, 4), len: if n < buf.len() { n } else { buf.len() } }
    var i: usize = 0
    while i < d.len {
        buf[i] = q[8 + i]
        i += 1
    }
    // the rest of the queue moves down
    let used = 8 + n
    i = used
    while i < s.len {
        q[i - used] = q[i]
        i += 1
    }
    s.len -= used
    Ok(d)
}

// Waits for a datagram and copies its data into the caller's buffer.
pub async fn recv_from(u: &mut Udp, buf: &mut [u8]) -> Result<From, Error> {
    loop {
        let s = &mut SOCKS[u.i as usize]
        s.rw = s.rw | event.me()
        match try_recv_from(u, buf) {
            Err(Error.Again) => {}
            r => return r,
        }
        await event.pending()
    }
}

// A datagram in the IPv4 packet f[ETH_HDR..end).
fn udp_input(f: &[u8], end: usize, src: u32, dst: u32) {
    if end - L4 < 8 {
        STATS.drop_udp +%= 1
        return
    }
    let ulen = get16(f, L4 + 4) as usize
    if ulen < 8 || ulen > end - L4 {
        STATS.drop_udp +%= 1
        return
    }
    let uend = L4 + ulen
    // a checksum of zero is "none"
    if get16(f, L4 + 6) != 0 &&
        sum_fold(sum_add(sum_pseudo(src, dst, P_UDP, ulen), f, L4, uend)) != 0 {
        STATS.drop_sum +%= 1
        return
    }
    let dport = get16(f, L4 + 2)
    if dport == 68 && DHCP.state != D_OFF {
        dhcp_input(f, L4 + 8, uend)
        return
    }
    let n = ulen - 8
    var i: usize = 0
    while i < mem.SOCKETS {
        let s = &mut SOCKS[i]
        if dport != 0 && s.port == dport {
            if n + 8 > mem.UDP - s.len {
                STATS.drop_udp +%= 1
                return
            }
            let q = &mut UQ[i * mem.UDP..(i + 1) * mem.UDP]
            let at = s.len
            q[at] = (src >> 24) as u8
            q[at + 1] = (src >> 16) as u8
            q[at + 2] = (src >> 8) as u8
            q[at + 3] = src as u8
            q[at + 4] = f[L4]
            q[at + 5] = f[L4 + 1]
            q[at + 6] = (n >> 8) as u8
            q[at + 7] = n as u8
            var k: usize = 0
            while k < n {
                q[at + 8 + k] = f[L4 + 8 + k]
                k += 1
            }
            s.len += 8 + n
            let w = s.rw
            s.rw = 0
            event.wake_set(w)
            return
        }
        i += 1
    }
    STATS.drop_udp +%= 1
}

// Starts a datagram of len bytes of data in out; udp_end checksums it.
fn udp_begin(out: &mut [u8; ..1514], mac: &[u8], src: u32, dst: u32, sport: u16, dport: u16, len: usize) {
    ip_begin(out, mac, P_UDP, src, dst, 8 + len)
    push16(out, sport)
    push16(out, dport)
    push16(out, (8 + len) as u16)
    push16(out, 0)
}

fn udp_end(out: &mut [u8; ..1514], src: u32, dst: u32) -> usize {
    var c = sum_fold(sum_add(sum_pseudo(src, dst, P_UDP, out.len() - L4), out, L4, out.len()))
    if c == 0 {
        c = 0xFFFF
    }
    set16(out, L4 + 6, c)
    eth_end(out)
}

fn utx_done() {
    UTX_FULL = false
    let w = UTXW
    UTXW = 0
    event.wake_set(w)
}

fn udp_output(now: u32, out: &mut [u8; ..1514]) -> usize {
    if !UTX_FULL {
        return 0
    }
    var mac: [u8; 6] = [0; 6]
    let r = resolve(UTX_DST, now, &mut mac)
    if r == R_WAIT {
        return 0
    }
    utx_done()
    if r == R_NONE {
        return 0
    }
    udp_begin(out, &mac, ADDR, UTX_DST, UTX_SPORT, UTX_DPORT, UTX_LEN)
    push_bytes(out, &UTX[0..UTX_LEN])
    udp_end(out, ADDR, UTX_DST)
}

fn udp_poll(now: u32) -> u32 {
    if !UTX_FULL {
        return IDLE_MS
    }
    if UTX_NEW {
        UTX_NEW = false
        UTX_AT = now +% UDP_HOLD
    }
    if !before(now, UTX_AT) {
        utx_done()
        return IDLE_MS
    }
    until(UTX_AT, now)
}
