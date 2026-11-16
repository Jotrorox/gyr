// IPv4 (RFC 791) as a host that never fragments and has no use for
// options, and ICMP echo (RFC 792). docs/net.md §6.

// A frame whose EtherType is IPv4. `mine`: it was sent to this station's
// address, not to all.
fn ip_input(f: &[u8], now: u32, out: &mut [u8; ..1514], mine: bool) -> usize {
    if f.len() < L4 {
        STATS.drop_ip +%= 1
        return 0
    }
    // version 4 and a header of five words: a header with options is not
    // parsed, the packet is dropped
    if f[ETH_HDR] != 0x45 {
        STATS.drop_ip +%= 1
        return 0
    }
    let total = get16(f, ETH_HDR + 2) as usize
    if total < IP_HDR || total > f.len() - ETH_HDR {
        STATS.drop_ip +%= 1
        return 0
    }
    // a fragment: more to come, or not the first
    if get16(f, ETH_HDR + 6) & 0x3FFF != 0 {
        STATS.drop_ip +%= 1
        return 0
    }
    if sum_fold(sum_add(0, f, ETH_HDR, L4)) != 0 {
        STATS.drop_sum +%= 1
        return 0
    }
    let src = get32(f, ETH_HDR + 12)
    let dst = get32(f, ETH_HDR + 16)
    let end = ETH_HDR + total
    let proto = f[ETH_HDR + 9]
    let host = ADDR != 0 && dst == ADDR
    let all = dst == 0xFFFF_FFFF || (ADDR != 0 && dst == (ADDR | (MASK ^ 0xFFFF_FFFF)))
    if proto == P_UDP {
        // a host without an address takes what its station is sent: the
        // DHCP server's answer is addressed to the address it offers
        if host || all || (ADDR == 0 && mine) {
            if host { arp_confirm(src, &f[6..12], now) }
            udp_input(f, end, src, dst)
            return 0
        }
    } else if host {
        arp_confirm(src, &f[6..12], now)
        if proto == P_ICMP {
            return icmp_input(f, end, src, out)
        }
        if proto == P_TCP {
            return tcp_input(f, end, src, now, out)
        }
    }
    STATS.drop_ip +%= 1
    0
}

// An echo request is answered with its own bytes, to the station that
// sent it; no other ICMP message is acted on, and none is sent.
fn icmp_input(f: &[u8], end: usize, src: u32, out: &mut [u8; ..1514]) -> usize {
    if end - L4 < 8 {
        STATS.drop_icmp +%= 1
        return 0
    }
    if sum_fold(sum_add(0, f, L4, end)) != 0 {
        STATS.drop_sum +%= 1
        return 0
    }
    if f[L4] != 8 || f[L4 + 1] != 0 {
        STATS.drop_icmp +%= 1
        return 0
    }
    ip_begin(out, &f[6..12], P_ICMP, ADDR, src, end - L4)
    push16(out, 0)        // echo reply, code 0
    push16(out, 0)        // the checksum, below
    push_bytes(out, &f[L4 + 4..end])
    let c = sum_fold(sum_add(0, out, L4, out.len()))
    set16(out, L4 + 2, c)
    eth_end(out)
}
