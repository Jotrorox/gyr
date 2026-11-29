// The DHCP client (RFC 2131, options of RFC 2132). docs/net.md §9a.
//
//     net.dhcp()                 // instead of net.set_addr(…)
//     let a = await net.up()     // the address of the lease
//
// DISCOVER, OFFER, REQUEST, ACK; then the lease is renewed with its
// server at T1, with anyone at T2, and the address is given up when the
// lease runs out. It asks for the subnet mask, a router and a name
// server, takes the first offer, and does not probe the address it is
// given.

use exec.event

const D_OFF: u8 = 0
const D_INIT: u8 = 1
const D_SELECTING: u8 = 2     // DISCOVER sent, waiting for an OFFER
const D_REQUESTING: u8 = 3    // REQUEST sent, waiting for the ACK
const D_BOUND: u8 = 4
const D_RENEWING: u8 = 5      // T1 passed: REQUEST to the lease's server
const D_REBINDING: u8 = 6     // T2 passed: REQUEST to every server

// Message types (option 53).
const DHCP_DISCOVER: u8 = 1
const DHCP_OFFER: u8 = 2
const DHCP_REQUEST: u8 = 3
const DHCP_ACK: u8 = 5
const DHCP_NAK: u8 = 6

// The first retransmission comes after DHCP_FIRST, each later one after
// twice as long, up to DHCP_SLOWEST (RFC 2131 §4.1, without its random
// second); a REQUEST not answered DHCP_REQUESTS times starts over. While
// renewing, the REQUEST goes again after half the time left, at least
// DHCP_RENEW_MIN (§4.4.5).
const DHCP_FIRST: u32 = 4_000
const DHCP_SLOWEST: u32 = 64_000
const DHCP_REQUESTS: u8 = 4
const DHCP_RENEW_MIN: u32 = 60

// How long a renewal waits for the server's station to answer ARP.
const DHCP_HOLD: u32 = 3_500

// A message is 300 bytes, BOOTP's minimum: 236 of header, the magic
// cookie, options, padding.
const DHCP_LEN: usize = 300
const DHCP_FIXED: usize = 240

struct Dhcp {
    state: u8,
    tries: u8,
    send: bool,      // a message is due
    xid: u32,
    server: u32,     // the server of the offer, then of the lease
    offered: u32,
    at: u32,         // when the message goes again, in ms
    tick: u32,       // the ms up to which the lease's seconds are counted
    t1: u32,         // seconds until renewing, until rebinding, and of lease left
    t2: u32,
    lease: u32,
    again: u32,      // seconds until the next REQUEST while renewing or rebinding
    holding: bool,   // a renewal waits for the server's station until `hold`
    hold: u32,
}

static var DHCP: Dhcp = Dhcp {
    state: 0, tries: 0, send: false, xid: 0, server: 0, offered: 0, at: 0, tick: 0, t1: 0, t2: 0,
    lease: 0, again: 0, holding: false, hold: 0,
}

// Turns the DHCP client on: the host has no address until a server
// leases one.
pub fn dhcp() {
    configure(0, 0, 0)
    DHCP.state = D_INIT
    kick()
}

// Seconds of the lease left (0 without one; 0xFFFF_FFFF: for ever).
pub fn lease() -> u32 { if DHCP.state >= D_BOUND { DHCP.lease } else { 0 } }

fn dhcp_restart() {
    configure(0, 0, 0)
    DHCP.state = D_INIT
}

fn dhcp_input(f: &[u8], lo: usize, to: usize) {
    let now = CLOCK_MS
    if to - lo < DHCP_FIXED || f[lo] != 2 || get32(f, lo + 4) != DHCP.xid ||
        get32(f, lo + 236) != 0x6382_5363 {
        STATS.drop_dhcp +%= 1
        return
    }
    var i: usize = 0
    while i < 6 {
        if f[lo + 28 + i] != MAC[i] {
            STATS.drop_dhcp +%= 1
            return
        }
        i += 1
    }
    var kind: u8 = 0
    var server: u32 = 0
    var lease: u32 = 0
    var mask: u32 = 0
    var router: u32 = 0
    var dns: u32 = 0
    var t1: u32 = 0
    var t2: u32 = 0
    var p = lo + DHCP_FIXED
    while p < to {
        let code = f[p]
        if code == 255 {
            break
        }
        if code == 0 {
            p += 1
        } else {
            // an option that says it is longer than the message: not a
            // message to act on
            if to - p < 2 || f[p + 1] as usize > to - p - 2 {
                STATS.drop_dhcp +%= 1
                return
            }
            let n = f[p + 1] as usize
            if code == 53 && n >= 1 {
                kind = f[p + 2]
            } else if n >= 4 {
                let v = get32(f, p + 2)
                if code == 54 {
                    server = v
                } else if code == 51 {
                    lease = v
                } else if code == 1 {
                    mask = v
                } else if code == 3 {
                    router = v
                } else if code == 6 {
                    dns = v
                } else if code == 58 {
                    t1 = v
                } else if code == 59 {
                    t2 = v
                }
            }
            p += 2 + n
        }
    }
    let yiaddr = get32(f, lo + 16)
    let d = &mut DHCP
    if d.state == D_SELECTING && kind == DHCP_OFFER && yiaddr != 0 && server != 0 {
        d.offered = yiaddr
        d.server = server
        d.state = D_REQUESTING
        d.tries = 0
        d.send = true
        return
    }
    if d.state == D_REQUESTING || d.state == D_RENEWING || d.state == D_REBINDING {
        if kind == DHCP_NAK {
            dhcp_restart()
            return
        }
        if kind == DHCP_ACK && yiaddr != 0 && lease != 0 {
            if server != 0 {
                d.server = server
            }
            // without T1 and T2 from the server: half and seven eighths of
            // the lease (RFC 2131 §4.4.5)
            if t1 == 0 || t1 > lease { t1 = lease / 2 }
            if t2 == 0 || t2 > lease || t2 < t1 { t2 = lease - lease / 8 }
            if t2 < t1 { t2 = t1 }
            d.lease = lease
            d.t1 = t1
            d.t2 = t2
            d.tick = now
            d.state = D_BOUND
            d.send = false
            DNS = dns
            configure(yiaddr, if mask != 0 { mask } else { 0xFFFF_FF00 }, router)
            return
        }
    }
    STATS.drop_dhcp +%= 1
}

fn dhcp_option32(out: &mut [u8; ..1514], code: u8, v: u32) {
    out.push(code)
    out.push(4)
    push32(out, v)
}

fn dhcp_output(now: u32, out: &mut [u8; ..1514]) -> usize {
    let d = &mut DHCP
    if !d.send {
        return 0
    }
    var mac: [u8; 6] = BROADCAST
    var src: u32 = 0
    var dst: u32 = 0xFFFF_FFFF
    if d.state == D_RENEWING {
        // to the server that gave the lease, once its station has
        // answered; if it does not within DHCP_HOLD, to every station
        let r = resolve(d.server, now, &mut mac)
        if r == R_WAIT {
            if !d.holding {
                d.holding = true
                d.hold = now +% DHCP_HOLD
            }
            if before(now, d.hold) {
                return 0
            }
        }
        d.holding = false
        if r == R_OK {
            dst = d.server
        } else {
            mac = BROADCAST
        }
    }
    if d.state == D_RENEWING || d.state == D_REBINDING {
        src = ADDR
    }
    d.send = false
    var step = DHCP_FIRST
    var k: u8 = 0
    while k < d.tries && step < DHCP_SLOWEST {
        step = step * 2
        k += 1
    }
    d.at = now +% step
    udp_begin(out, &mac, src, dst, 68, 67, DHCP_LEN)
    out.push(1)              // BOOTREQUEST
    out.push(1)              // Ethernet
    out.push(6)
    out.push(0)
    push32(out, d.xid)
    push16(out, 0)           // secs
    // without an address the answer must come by broadcast
    push16(out, if src == 0 { 0x8000 } else { 0 })
    push32(out, src)         // ciaddr
    push_zeros(out, 12)      // yiaddr, siaddr, giaddr
    push_bytes(out, &MAC)
    push_zeros(out, 10 + 64 + 128)
    push32(out, 0x6382_5363)
    out.push(53)
    out.push(1)
    out.push(if d.state == D_SELECTING { DHCP_DISCOVER } else { DHCP_REQUEST })
    if d.state == D_REQUESTING {
        dhcp_option32(out, 50, d.offered)
        dhcp_option32(out, 54, d.server)
    }
    out.push(55)             // what the answer should say: mask, router, name server
    out.push(3)
    out.push(1)
    out.push(3)
    out.push(6)
    out.push(255)
    push_zeros(out, L4 + 8 + DHCP_LEN - out.len())
    udp_end(out, src, dst)
}

// The seconds that have passed since d.tick, taken off v (0xFFFF_FFFF is
// for ever).
fn dhcp_less(v: u32, secs: u32) -> u32 {
    if v == 0xFFFF_FFFF {
        v
    } else if v > secs {
        v - secs
    } else {
        0
    }
}

fn dhcp_poll(now: u32) -> u32 {
    let d = &mut DHCP
    if d.state == D_OFF {
        return IDLE_MS
    }
    if d.state >= D_BOUND {
        // a lease: its seconds
        let secs = (now -% d.tick) / 1000
        if secs > 0 {
            d.tick = d.tick +% secs * 1000
            d.t1 = dhcp_less(d.t1, secs)
            d.t2 = dhcp_less(d.t2, secs)
            d.lease = dhcp_less(d.lease, secs)
            d.again = dhcp_less(d.again, secs)
        }
        if d.lease == 0 {
            // over: the address is given up, and the client starts again
            dhcp_restart()
        }
    } else if d.state != D_INIT && !d.send && !before(now, d.at) {
        // no answer to the DISCOVER or the REQUEST
        if d.state == D_REQUESTING && d.tries + 1 >= DHCP_REQUESTS {
            d.state = D_INIT
        } else {
            if d.tries < 255 {
                d.tries += 1
            }
            d.send = true
        }
    }
    if d.state == D_INIT {
        d.xid = random()
        d.state = D_SELECTING
        d.tries = 0
        d.holding = false
        d.send = true
    }
    if d.state == D_SELECTING || d.state == D_REQUESTING {
        return if d.send { 0 } else { until(d.at, now) }
    }
    if d.state == D_BOUND && d.t1 == 0 {
        d.state = D_RENEWING
        d.tries = 0
        d.again = 0
    }
    if d.state == D_RENEWING && d.t2 == 0 {
        d.state = D_REBINDING
        d.holding = false
        d.again = 0
    }
    if d.state != D_BOUND && d.again == 0 {
        // the REQUEST, and again after half of what is left of this phase
        let left = if d.state == D_RENEWING { d.t2 } else { d.lease }
        d.again = if left / 2 > DHCP_RENEW_MIN { left / 2 } else { DHCP_RENEW_MIN }
        d.send = true
    }
    if d.send {
        return if d.holding { until(d.hold, now) } else { 0 }
    }
    // asleep until the next of them, counted in whole seconds
    var next = d.lease
    if d.state == D_BOUND {
        if d.t1 < next { next = d.t1 }
    } else {
        if d.again < next { next = d.again }
        if d.state == D_RENEWING && d.t2 < next { next = d.t2 }
    }
    if next >= IDLE_MS / 1000 {
        return IDLE_MS
    }
    if next == 0 {
        return 0
    }
    next * 1000 - (now -% d.tick) % 1000
}
