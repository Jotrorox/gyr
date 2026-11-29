// ARP (RFC 826) for IPv4 over Ethernet, with a small cache (docs/net.md
// §5). Nothing waits in the cache: whoever has a packet for an address
// asks resolve() each time it tries to send, and goes on holding its
// packet (a connection its segment, a socket its datagram) until the
// answer is there or its own timer gives up.

const ARP_ENTRIES: usize = 8

// How long an answer is believed, how long a request waits for one, and
// how many requests are sent before the address counts as not there.
const ARP_TTL: u32 = 60_000
const ARP_RETRY: u32 = 1_000
const ARP_TRIES: u8 = 3

const A_FREE: u8 = 0
const A_ASK: u8 = 1      // a request is to be sent
const A_ASKED: u8 = 2    // a request was sent at `at`
const A_VALID: u8 = 3    // mac is ip's, confirmed at `at`

struct ArpEntry {
    ip: u32,
    mac: [u8; 6],
    state: u8,
    tries: u8,
    at: u32,
}

static var ARP: [ArpEntry; ARP_ENTRIES] = [ArpEntry { ip: 0, mac: [0; 6], state: 0, tries: 0, at: 0 }; ARP_ENTRIES]

// What resolve() found.
const R_OK: u8 = 0       // mac is the station to send to
const R_WAIT: u8 = 1     // asked; try again later
const R_NONE: u8 = 2     // no route to dst

fn arp_find(ip: u32) -> usize {
    var i: usize = 0
    while i < ARP_ENTRIES {
        if ARP[i].state != A_FREE && ARP[i].ip == ip {
            return i
        }
        i += 1
    }
    ARP_ENTRIES
}

// An entry for a new address: a free one, else the valid one confirmed
// longest ago, else the one asked for longest ago.
fn arp_slot(now: u32) -> usize {
    var best: usize = 0
    var best_rank: u8 = 0
    var best_age: u32 = 0
    var i: usize = 0
    while i < ARP_ENTRIES {
        let e = &ARP[i]
        if e.state == A_FREE {
            return i
        }
        let rank: u8 = if e.state == A_VALID { 2 } else { 1 }
        let age = now -% e.at
        if rank > best_rank || (rank == best_rank && age >= best_age) {
            best = i
            best_rank = rank
            best_age = age
        }
        i += 1
    }
    best
}

// The station a packet for dst goes to, into mac: dst's own on the local
// network, the gateway's beyond it, every station for a broadcast.
fn resolve(dst: u32, now: u32, mac: &mut [u8; 6]) -> u8 {
    if dst == 0xFFFF_FFFF || (ADDR != 0 && dst == (ADDR | (MASK ^ 0xFFFF_FFFF))) {
        mac = BROADCAST
        return R_OK
    }
    if ADDR == 0 {
        return R_NONE
    }
    var hop = dst
    if (dst ^ ADDR) & MASK != 0 {
        if GATEWAY == 0 {
            return R_NONE
        }
        hop = GATEWAY
    }
    if hop == ADDR {
        mac = MAC
        return R_OK
    }
    let k = arp_find(hop)
    if k < ARP_ENTRIES {
        if ARP[k].state == A_VALID {
            mac = ARP[k].mac
            return R_OK
        }
        return R_WAIT
    }
    let s = arp_slot(now)
    ARP[s] = ArpEntry { ip: hop, mac: [0; 6], state: A_ASK, tries: 0, at: now }
    R_WAIT
}

// ip is at mac, said an ARP packet: an entry for ip takes it; a new entry
// is made only when `add` (the packet was for this host).
fn arp_learn(ip: u32, mac: &[u8], now: u32, add: bool) {
    if ip == 0 || ip == ADDR {
        return
    }
    var k = arp_find(ip)
    if k == ARP_ENTRIES {
        if !add {
            return
        }
        k = arp_slot(now)
    }
    var m: [u8; 6] = [0; 6]
    var i: usize = 0
    while i < 6 {
        m[i] = mac[i]
        i += 1
    }
    ARP[k] = ArpEntry { ip: ip, mac: m, state: A_VALID, tries: 0, at: now }
}

// A packet came from ip at mac: a valid entry that says the same is
// confirmed. Nothing is learned from an IP packet.
fn arp_confirm(ip: u32, mac: &[u8], now: u32) {
    let k = arp_find(ip)
    if k == ARP_ENTRIES || ARP[k].state != A_VALID {
        return
    }
    var i: usize = 0
    while i < 6 {
        if ARP[k].mac[i] != mac[i] {
            return
        }
        i += 1
    }
    ARP[k].at = now
}

// The 28 bytes of an ARP packet after the Ethernet header.
fn arp_packet(out: &mut [u8; ..1514], op: u16, tha: &[u8], tpa: u32) {
    push16(out, 1)        // Ethernet
    push16(out, ETH_IP)   // IPv4
    out.push(6)
    out.push(4)
    push16(out, op)
    push_bytes(out, &MAC)
    push32(out, ADDR)
    push_bytes(out, tha)
    push32(out, tpa)
}

fn arp_input(f: &[u8], now: u32, out: &mut [u8; ..1514]) -> usize {
    if f.len() < ETH_HDR + 28 || get16(f, 14) != 1 || get16(f, 16) != ETH_IP || f[18] != 6 ||
        f[19] != 4 {
        STATS.drop_arp +%= 1
        return 0
    }
    let op = get16(f, 20)
    let spa = get32(f, 28)
    let tpa = get32(f, 38)
    if op != 1 && op != 2 {
        STATS.drop_arp +%= 1
        return 0
    }
    let ours = ADDR != 0 && tpa == ADDR
    arp_learn(spa, &f[22..28], now, ours)
    if op == 1 && ours {
        eth_begin(out, &f[22..28], ETH_ARP)
        arp_packet(out, 2, &f[22..28], spa)
        return eth_end(out)
    }
    0
}

fn arp_output(now: u32, out: &mut [u8; ..1514]) -> usize {
    var i: usize = 0
    while i < ARP_ENTRIES {
        if ARP[i].state == A_ASK {
            ARP[i].state = A_ASKED
            ARP[i].at = now
            ARP[i].tries += 1
            eth_begin(out, &BROADCAST, ETH_ARP)
            arp_packet(out, 1, &[0, 0, 0, 0, 0, 0], ARP[i].ip)
            return eth_end(out)
        }
        i += 1
    }
    0
}

fn arp_poll(now: u32) -> u32 {
    var wait: u32 = IDLE_MS
    var i: usize = 0
    while i < ARP_ENTRIES {
        let e = &mut ARP[i]
        if e.state == A_ASKED {
            if !before(now, e.at +% ARP_RETRY) {
                if e.tries >= ARP_TRIES {
                    e.state = A_FREE
                } else {
                    e.state = A_ASK
                    wait = 0
                }
            } else {
                wait = sooner(wait, until(e.at +% ARP_RETRY, now))
            }
        } else if e.state == A_VALID {
            if !before(now, e.at +% ARP_TTL) {
                e.state = A_FREE
            } else {
                wait = sooner(wait, until(e.at +% ARP_TTL, now))
            }
        } else if e.state == A_ASK {
            wait = 0
        }
        i += 1
    }
    wait
}
