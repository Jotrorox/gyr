// TCP (RFC 9293, with RFC 6298's retransmission timer, RFC 1122's
// delayed ACK and window rules, RFC 5961's answer to a reset or a SYN
// that is not exact). docs/net.md §8 has the state table, the timers and
// what is deliberately not here: no reassembly of segments that arrive
// out of order (they are dropped and acknowledged again), no congestion
// window, no options but the SYN's maximum segment size.

use exec.event
use net.mem

// The states (RFC 9293 §3.3.2), which state() gives. LISTEN is a
// listener's, not a connection's: a connection begins at the SYN.
pub const CLOSED: u8 = 0
pub const SYN_SENT: u8 = 1
pub const SYN_RCVD: u8 = 2
pub const ESTABLISHED: u8 = 3
pub const FIN_WAIT_1: u8 = 4
pub const FIN_WAIT_2: u8 = 5
pub const CLOSE_WAIT: u8 = 6
pub const CLOSING: u8 = 7
pub const LAST_ACK: u8 = 8
pub const TIME_WAIT: u8 = 9

// A connection's flags.
const F_OWNED: u16 = 0x001     // a TcpStream names it
const F_ACK_NOW: u16 = 0x002   // an ACK goes out at the next output
const F_DACK: u16 = 0x004      // an ACK is delayed until `dack`
const F_FIN: u16 = 0x008       // this end has closed: a FIN follows the data
const F_NAGLE: u16 = 0x010     // hold a small segment while data is unacknowledged
const F_ACCEPT: u16 = 0x020    // established, waiting for its listener's accept
const F_TIMER: u16 = 0x040     // `timer` runs
const F_RST: u16 = 0x080       // aborted: a reset goes out, then the slot is free
const F_PERSIST: u16 = 0x100   // the timer is the persist timer: the peer's window is shut
const F_PROBE: u16 = 0x200     // the persist timer came: one byte goes past the window
const F_RTT: u16 = 0x400       // rtt_seq is being timed

// Why a connection ended.
const E_NONE: u8 = 0
const E_RESET: u8 = 1
const E_REFUSED: u8 = 2
const E_TIMEOUT: u8 = 3

// Header flags.
const T_FIN: u8 = 0x01
const T_SYN: u8 = 0x02
const T_RST: u8 = 0x04
const T_PSH: u8 = 0x08
const T_ACK: u8 = 0x10

// Times, in ms. The retransmission timeout starts at RTO_INIT (RFC 6298),
// follows the measured round trip between RTO_MIN and RTO_MAX, and
// doubles at every timeout; a segment is given up after RETRIES
// retransmissions, a SYN after SYN_RETRIES. An ACK is delayed DELACK at
// most. TIME-WAIT lasts TIME_WAIT_MS (2 MSL with an MSL of 5 s: the slot
// is one of few), and a connection this end has closed waits
// FIN_WAIT_MS in FIN-WAIT-2 for the peer's FIN.
const RTO_INIT: u32 = 1_000
const RTO_MIN: u32 = 200
const RTO_MAX: u32 = 60_000
const RETRIES: u8 = 8
const SYN_RETRIES: u8 = 5
const DELACK: u32 = 40
const TIME_WAIT_MS: u32 = 10_000
const FIN_WAIT_MS: u32 = 60_000

// The segment size assumed of a peer that names none (RFC 9293 §3.7.1),
// and the largest an Ethernet frame carries.
const MSS_DEFAULT: u16 = 536
const MSS_MAX: usize = 1460

const LISTENERS: usize = 4

struct Listen {
    port: u16,     // 0: free
    limit: u8,     // connections of this listener that may exist at a time
    aw: u32,       // tasks waiting in accept
}

static var LISTEN: [Listen; LISTENERS] = [Listen { port: 0, limit: 0, aw: 0 }; LISTENERS]

// Where output() goes on, so that every connection gets its turn.
static var TURN: usize = 0

// A segment's header, read.
struct Seg {
    src: u32,
    sport: u16,
    dport: u16,
    seq: u32,
    ack: u32,
    fl: u8,
    wnd: u16,
    mss: u16,       // the MSS option's value; 0: none
    data: usize,    // where its data starts in the frame
    len: usize,     // bytes of data
}

fn has(t: &mem.Tcb, f: u16) -> bool { t.flags & f != 0 }

fn set(t: &mut mem.Tcb, f: u16) { t.flags = t.flags | f }

fn clr(t: &mut mem.Tcb, f: u16) { t.flags = t.flags & (f ^ 0xFFFF) }

fn wake(t: &mut mem.Tcb) {
    let w = t.rxw | t.txw
    t.rxw = 0
    t.txw = 0
    event.wake_set(w)
}

fn timer_start(t: &mut mem.Tcb, at: u32) {
    t.timer = at
    set(t, F_TIMER)
}

// The segment size this end asks for: what its receive buffer holds, at
// most a frame's.
fn our_mss() -> u16 { if mem.RX < MSS_MAX { mem.RX as u16 } else { MSS_MAX as u16 } }

// The retransmission timeout from the round-trip estimate (RFC 6298 §2).
fn rto_of(t: &mem.Tcb) -> u16 {
    if t.srtt == 0 {
        return RTO_INIT as u16
    }
    let v = 4 * t.rttvar as u32
    var r = t.srtt as u32 + if v > 1 { v } else { 1 }
    if r < RTO_MIN { r = RTO_MIN }
    if r > RTO_MAX { r = RTO_MAX }
    r as u16
}

// A round trip of r ms was measured.
fn rtt_sample(t: &mut mem.Tcb, sample: u32) {
    var r = sample
    if r < 1 { r = 1 }
    if r > RTO_MAX { r = RTO_MAX }
    if t.srtt == 0 {
        t.srtt = r as u16
        t.rttvar = (r / 2) as u16
    } else {
        let s = t.srtt as u32
        let d = if s > r { s - r } else { r - s }
        t.rttvar = ((3 * t.rttvar as u32 + d) / 4) as u16
        t.srtt = ((7 * s + r) / 8) as u16
    }
    t.rto = rto_of(t)
}

// The window to advertise: the room in the receive ring, except that the
// right edge moves only by a segment or half the buffer at a time (RFC
// 1122 §4.2.3.3, the receiver's side of the silly window syndrome) and
// never back.
fn window(t: &mut mem.Tcb) -> u16 {
    let room = (mem.RX - t.rx_len as usize) as u32
    let shown = t.rcv_adv -% t.rcv_nxt
    let step = if mem.RX / 2 < our_mss() as usize { mem.RX / 2 } else { our_mss() as usize }
    if room >= shown +% step as u32 || shown > room {
        t.rcv_adv = t.rcv_nxt +% room
        return room as u16
    }
    shown as u16
}

// Whether reading has opened the window enough to tell the peer.
fn window_opened(t: &mem.Tcb) -> bool {
    let room = (mem.RX - t.rx_len as usize) as u32
    let shown = t.rcv_adv -% t.rcv_nxt
    let step = if mem.RX / 2 < our_mss() as usize { mem.RX / 2 } else { our_mss() as usize }
    room >= shown +% step as u32
}

fn slot_free(t: &mem.Tcb) -> bool { t.state == CLOSED && t.flags & (F_OWNED | F_RST) == 0 }

// The connection is over, because of err (E_NONE: it closed as it
// should). Whoever waits on it is woken; a connection nobody holds is
// free at once, one a TcpStream names when that is closed.
fn tcp_drop(i: usize, err: u8) {
    let t = mem.tcb(i)
    t.state = CLOSED
    t.err = err
    if err != E_NONE {
        t.rx_len = 0
    }
    t.tx_len = 0
    t.flags = t.flags & F_OWNED
    wake(t)
    if t.flags == 0 {
        mem.clear(i)
    }
}

// Aborts a connection: a reset goes out at the next output, then the
// slot is free.
fn tcp_abort(i: usize) {
    let t = mem.tcb(i)
    let synced = t.state != CLOSED && t.state != SYN_SENT
    t.state = CLOSED
    t.err = E_RESET
    t.rx_len = 0
    t.tx_len = 0
    t.flags = t.flags & F_OWNED
    if synced {
        set(t, F_RST)
    }
    wake(t)
    if t.flags == 0 {
        mem.clear(i)
    }
}

// A free slot, or CONNECTIONS. A passive open may take the connection
// that has been in TIME-WAIT longest when none is free.
fn tcp_slot(recycle: bool) -> usize {
    var i: usize = 0
    while i < mem.CONNECTIONS {
        if slot_free(mem.tcb(i)) {
            mem.clear(i)
            return i
        }
        i += 1
    }
    if recycle {
        i = 0
        while i < mem.CONNECTIONS {
            let t = mem.tcb(i)
            if t.state == TIME_WAIT && !has(t, F_OWNED) {
                mem.clear(i)
                return i
            }
            i += 1
        }
    }
    mem.CONNECTIONS
}

fn tcp_find(src: u32, sport: u16, dport: u16) -> usize {
    var i: usize = 0
    while i < mem.CONNECTIONS {
        let t = mem.tcb(i)
        if t.state != CLOSED && t.lport == dport && t.rport == sport && t.raddr == src {
            return i
        }
        i += 1
    }
    mem.CONNECTIONS
}

fn tcp_port_in_use(port: u16) -> bool {
    var i: usize = 0
    while i < mem.CONNECTIONS {
        let t = mem.tcb(i)
        if !slot_free(t) && t.lport == port { return true }
        i += 1
    }
    i = 0
    while i < LISTENERS {
        if LISTEN[i].port == port { return true }
        i += 1
    }
    false
}

// The connections listener l (plus one) has.
fn listener_count(l1: u8) -> usize {
    var n: usize = 0
    var i: usize = 0
    while i < mem.CONNECTIONS {
        let t = mem.tcb(i)
        if t.listener == l1 && !slot_free(t) { n += 1 }
        i += 1
    }
    n
}

// ---- segments out -----------------------------------------------------------

// Starts a segment in out: the IPv4 and TCP headers, with the MSS option
// when mss is not 0, for len bytes of data that follow.
fn tcp_begin(out: &mut [u8; ..1514], mac: &[u8], dst: u32, sport: u16, dport: u16, seq: u32,
    ack: u32, fl: u8, wnd: u16, mss: u16, len: usize) {
    let hl: usize = if mss != 0 { 24 } else { 20 }
    ip_begin(out, mac, P_TCP, ADDR, dst, hl + len)
    push16(out, sport)
    push16(out, dport)
    push32(out, seq)
    push32(out, ack)
    out.push(((hl / 4) << 4) as u8)
    out.push(fl)
    push16(out, wnd)
    push16(out, 0)
    push16(out, 0)
    if mss != 0 {
        out.push(2)
        out.push(4)
        push16(out, mss)
    }
}

fn tcp_end(out: &mut [u8; ..1514], dst: u32) -> usize {
    let c = sum_fold(sum_add(sum_pseudo(ADDR, dst, P_TCP, out.len() - L4), out, L4, out.len()))
    set16(out, L4 + 16, c)
    eth_end(out)
}

// The reset that answers a segment nothing here has a use for (RFC 9293
// §3.10.7.1), to the station it came from.
fn tcp_refuse(f: &[u8], s: &Seg, out: &mut [u8; ..1514]) -> usize {
    STATS.resets +%= 1
    if s.fl & T_ACK != 0 {
        tcp_begin(out, &f[6..12], s.src, s.dport, s.sport, s.ack, 0, T_RST, 0, 0, 0)
    } else {
        var n = s.len as u32
        if s.fl & T_SYN != 0 { n += 1 }
        if s.fl & T_FIN != 0 { n += 1 }
        tcp_begin(out, &f[6..12], s.src, s.dport, s.sport, 0, s.seq +% n, T_RST | T_ACK, 0, 0, 0)
    }
    tcp_end(out, s.src)
}

// The next segment connection i has to send, or 0.
fn tcp_output(i: usize, now: u32, out: &mut [u8; ..1514]) -> usize {
    let t = mem.tcb(i)
    var mac: [u8; 6] = [0; 6]
    if has(t, F_RST) {
        // an abort: the reset, if the peer's station is known, and the slot
        let r = resolve(t.raddr, now, &mut mac)
        var n: usize = 0
        if r == R_OK {
            STATS.resets +%= 1
            tcp_begin(out, &mac, t.raddr, t.lport, t.rport, t.snd_nxt, t.rcv_nxt, T_RST | T_ACK, 0,
                0, 0)
            n = tcp_end(out, t.raddr)
        }
        clr(t, F_RST)
        if t.flags == 0 {
            mem.clear(i)
        }
        return n
    }
    if t.state == CLOSED {
        return 0
    }
    var fl: u8 = T_ACK
    var len: usize = 0
    var mss: u16 = 0
    var fin = false
    let sent = (t.snd_nxt -% t.snd_una) as usize
    if t.state == SYN_SENT || t.state == SYN_RCVD {
        if sent != 0 {
            return 0
        }
        fl = if t.state == SYN_SENT { T_SYN } else { T_SYN | T_ACK }
        mss = our_mss()
    } else {
        let buffered = t.tx_len as usize
        let avail = if sent < buffered { buffered - sent } else { 0 }
        let usable = if t.snd_wnd as usize > sent { t.snd_wnd as usize - sent } else { 0 }
        len = if avail < usable { avail } else { usable }
        if len > t.mss as usize { len = t.mss as usize }
        if has(t, F_PROBE) {
            clr(t, F_PROBE)
            if len == 0 && avail > 0 { len = 1 }
        }
        // Nagle (RFC 896), when asked for: less than a segment waits
        // while anything is unacknowledged
        if has(t, F_NAGLE) && len > 0 && len < t.mss as usize && sent > 0 { len = 0 }
        // the FIN follows the last byte, the first time (ESTABLISHED,
        // CLOSE-WAIT) and again until it is acknowledged
        fin = has(t, F_FIN) && sent <= buffered && len == avail && t.state != FIN_WAIT_2 &&
            t.state != TIME_WAIT
        if len == 0 && !fin && !has(t, F_ACK_NOW) {
            // data, no window and nothing in flight: the persist timer
            if avail > 0 && usable == 0 && sent == 0 && !has(t, F_TIMER) {
                set(t, F_PERSIST)
                timer_start(t, now +% t.rto as u32)
            }
            return 0
        }
        if fin { fl = fl | T_FIN }
        if len > 0 && len == avail { fl = fl | T_PSH }
    }
    let takes = len > 0 || fin || fl & T_SYN != 0
    if resolve(t.raddr, now, &mut mac) != R_OK {
        // the peer's station is being asked for: the timer runs meanwhile,
        // so a peer that is not there ends the connection
        if takes && !has(t, F_TIMER) {
            timer_start(t, now +% t.rto as u32)
        }
        return 0
    }
    let seq = t.snd_nxt
    let ack = if fl & T_ACK != 0 { t.rcv_nxt } else { 0 }
    tcp_begin(out, &mac, t.raddr, t.lport, t.rport, seq, ack, fl, window(t), mss, len)
    let ring = mem.tx(i)
    var at = (t.tx_head as usize + sent) % mem.TX
    var k: usize = 0
    while k < len {
        out.push(ring[at])
        at += 1
        if at == mem.TX { at = 0 }
        k += 1
    }
    var n = len as u32
    if fin { n += 1 }
    if fl & T_SYN != 0 { n += 1 }
    t.snd_nxt = seq +% n
    if before(t.snd_max, t.snd_nxt) {
        t.snd_max = t.snd_nxt
        // only what is sent for the first time is timed (Karn's rule)
        if !has(t, F_RTT) {
            set(t, F_RTT)
            t.rtt_seq = seq
            t.rtt_at = now
        }
    }
    if takes && !has(t, F_TIMER) {
        timer_start(t, now +% t.rto as u32)
    }
    if fin {
        if t.state == ESTABLISHED {
            t.state = FIN_WAIT_1
        } else if t.state == CLOSE_WAIT {
            t.state = LAST_ACK
        }
    }
    clr(t, F_ACK_NOW | F_DACK)
    tcp_end(out, t.raddr)
}

fn tcp_output_any(now: u32, out: &mut [u8; ..1514]) -> usize {
    var k: usize = 0
    while k < mem.CONNECTIONS {
        let i = (TURN + k) % mem.CONNECTIONS
        let n = tcp_output(i, now, out)
        if n > 0 {
            TURN = (i + 1) % mem.CONNECTIONS
            return n
        }
        k += 1
    }
    0
}

// ---- timers -----------------------------------------------------------------

fn tcp_timeout(i: usize, now: u32) {
    let t = mem.tcb(i)
    clr(t, F_TIMER)
    if t.state == TIME_WAIT || t.state == FIN_WAIT_2 {
        tcp_drop(i, E_NONE)
        return
    }
    var rto = 2 * t.rto as u32
    if rto > RTO_MAX { rto = RTO_MAX }
    t.rto = rto as u16
    if has(t, F_PERSIST) {
        // a window probe; they go on for as long as the peer answers
        t.snd_nxt = t.snd_una
        set(t, F_PROBE)
        timer_start(t, now +% rto)
        return
    }
    let limit = if t.state == SYN_SENT || t.state == SYN_RCVD { SYN_RETRIES } else { RETRIES }
    if t.retries >= limit {
        tcp_drop(i, E_TIMEOUT)
        return
    }
    t.retries += 1
    // everything from the oldest unacknowledged byte goes again
    t.snd_nxt = t.snd_una
    clr(t, F_RTT)
    timer_start(t, now +% rto)
}

fn tcp_poll(now: u32) -> u32 {
    var wait: u32 = IDLE_MS
    var i: usize = 0
    while i < mem.CONNECTIONS {
        let t = mem.tcb(i)
        if t.state != CLOSED {
            // closed by this end and waiting for the peer's FIN: not for ever
            if t.state == FIN_WAIT_2 && !has(t, F_OWNED | F_TIMER) {
                timer_start(t, now +% FIN_WAIT_MS)
            }
            if has(t, F_TIMER) {
                if !before(now, t.timer) {
                    tcp_timeout(i, now)
                    wait = 0
                } else {
                    wait = sooner(wait, until(t.timer, now))
                }
            }
            if has(t, F_DACK) {
                if !before(now, t.dack) {
                    clr(t, F_DACK)
                    set(t, F_ACK_NOW)
                    wait = 0
                } else {
                    wait = sooner(wait, until(t.dack, now))
                }
            }
        }
        i += 1
    }
    wait
}

// ---- segments in ------------------------------------------------------------

// The MSS option among the options f[lo..to), or 0.
fn tcp_mss_option(f: &[u8], lo: usize, to: usize) -> u16 {
    var p = lo
    while p < to {
        let kind = f[p]
        if kind == 0 {
            return 0
        }
        if kind == 1 {
            p += 1
        } else {
            if to - p < 2 {
                return 0
            }
            let n = f[p + 1] as usize
            if n < 2 || n > to - p {
                return 0
            }
            if kind == 2 && n == 4 {
                return get16(f, p + 2)
            }
            p += n
        }
    }
    0
}

// The segment size to send a peer that asked for `asked` (0: nothing).
fn peer_mss(asked: u16) -> u16 {
    var m = if asked == 0 { MSS_DEFAULT as usize } else { asked as usize }
    if m > MSS_MAX { m = MSS_MAX }
    if m > mem.TX { m = mem.TX }
    if m < 1 { m = 1 }
    m as u16
}

// A TCP segment in the IPv4 packet f[ETH_HDR..end) from src.
fn tcp_input(f: &[u8], end: usize, src: u32, now: u32, out: &mut [u8; ..1514]) -> usize {
    let total = end - L4
    if total < 20 {
        STATS.drop_tcp +%= 1
        return 0
    }
    let doff = (f[L4 + 12] >> 4) as usize * 4
    if doff < 20 || doff > total {
        STATS.drop_tcp +%= 1
        return 0
    }
    if sum_fold(sum_add(sum_pseudo(src, ADDR, P_TCP, total), f, L4, end)) != 0 {
        STATS.drop_sum +%= 1
        return 0
    }
    let s = Seg {
        src: src, sport: get16(f, L4), dport: get16(f, L4 + 2), seq: get32(f, L4 + 4),
        ack: get32(f, L4 + 8), fl: f[L4 + 13], wnd: get16(f, L4 + 14),
        mss: tcp_mss_option(f, L4 + 20, L4 + doff), data: L4 + doff, len: total - doff,
    }
    let i = tcp_find(src, s.sport, s.dport)
    if i < mem.CONNECTIONS {
        if mem.tcb(i).state == SYN_SENT {
            return tcp_syn_sent(i, f, &s, now, out)
        }
        return tcp_segment(i, f, &s, now, out)
    }
    if s.fl & T_RST != 0 {
        STATS.drop_tcp +%= 1
        return 0
    }
    if s.fl & (T_SYN | T_ACK) == T_SYN {
        var l: usize = 0
        while l < LISTENERS {
            if s.dport != 0 && LISTEN[l].port == s.dport {
                tcp_passive(l, &s, now)
                return 0
            }
            l += 1
        }
    }
    tcp_refuse(f, &s, out)
}

// A SYN for listener l: a connection in SYN-RECEIVED, if the listener is
// below its limit and a slot is free; else the SYN is dropped, and the
// peer's retransmission tries again.
fn tcp_passive(l: usize, s: &Seg, now: u32) {
    if listener_count((l + 1) as u8) >= LISTEN[l].limit as usize {
        STATS.drop_syn +%= 1
        return
    }
    let i = tcp_slot(true)
    if i == mem.CONNECTIONS {
        STATS.drop_syn +%= 1
        return
    }
    let t = mem.tcb(i)
    t.state = SYN_RCVD
    t.listener = (l + 1) as u8
    t.lport = s.dport
    t.rport = s.sport
    t.raddr = s.src
    let iss = random()
    t.snd_una = iss
    t.snd_nxt = iss
    t.snd_max = iss
    t.snd_wnd = s.wnd
    t.snd_wl1 = s.seq
    t.snd_wl2 = iss
    t.rcv_nxt = s.seq +% 1
    t.rcv_adv = t.rcv_nxt
    t.mss = peer_mss(s.mss)
    t.rto = RTO_INIT as u16
}

// A segment for a connection in SYN-SENT (RFC 9293 §3.10.7.3).
fn tcp_syn_sent(i: usize, f: &[u8], s: &Seg, now: u32, out: &mut [u8; ..1514]) -> usize {
    let t = mem.tcb(i)
    let acks = s.fl & T_ACK != 0
    if acks && (!before(t.snd_una, s.ack) || before(t.snd_max, s.ack)) {
        // an ACK of something never sent
        if s.fl & T_RST != 0 {
            STATS.drop_tcp +%= 1
            return 0
        }
        return tcp_refuse(f, s, out)
    }
    if s.fl & T_RST != 0 {
        if acks {
            tcp_drop(i, E_REFUSED)
        } else {
            STATS.drop_tcp +%= 1
        }
        return 0
    }
    if s.fl & T_SYN == 0 {
        STATS.drop_tcp +%= 1
        return 0
    }
    t.rcv_nxt = s.seq +% 1
    t.rcv_adv = t.rcv_nxt +% (mem.RX - t.rx_len as usize) as u32
    t.mss = peer_mss(s.mss)
    t.snd_wnd = s.wnd
    t.snd_wl1 = s.seq
    t.retries = 0
    if acks && has(t, F_RTT) {
        rtt_sample(t, now -% t.rtt_at)
    }
    clr(t, F_TIMER | F_RTT)
    if acks {
        t.snd_una = s.ack
        t.snd_wl2 = s.ack
        t.state = ESTABLISHED
        set(t, F_ACK_NOW)
        wake(t)
    } else {
        // both ends opened at once: the SYN goes again, with an ACK
        t.state = SYN_RCVD
        t.snd_nxt = t.snd_una
        t.snd_wl2 = t.snd_una
    }
    0
}

// A segment for a connection in any state from SYN-RECEIVED on (RFC
// 9293 §3.10.7.4).
fn tcp_segment(i: usize, f: &[u8], s: &Seg, now: u32, out: &mut [u8; ..1514]) -> usize {
    let t = mem.tcb(i)
    let room = mem.RX - t.rx_len as usize
    // A reset is taken only at exactly the next sequence number expected;
    // one inside the window is answered with an ACK, any other dropped
    // (RFC 5961 §3).
    if s.fl & T_RST != 0 {
        if s.seq == t.rcv_nxt {
            tcp_drop(i, if t.state == SYN_RCVD && t.listener == 0 { E_REFUSED } else { E_RESET })
        } else {
            if (s.seq -% t.rcv_nxt) < room as u32 {
                set(t, F_ACK_NOW)
            }
            STATS.drop_tcp +%= 1
        }
        return 0
    }
    if s.fl & T_SYN != 0 {
        // the peer's SYN again in SYN-RECEIVED: the answer goes again;
        // elsewhere a SYN is answered with an ACK (RFC 5961 §4)
        if t.state == SYN_RCVD && s.seq +% 1 == t.rcv_nxt {
            t.snd_nxt = t.snd_una
        } else {
            set(t, F_ACK_NOW)
        }
        return 0
    }
    // Sequence: data is taken only from a segment that starts at or
    // before the next byte expected and reaches it. What lies ahead is
    // not kept: inside the window its acknowledgment still counts, and
    // an ACK says again what is expected.
    var data = s.data
    var len = s.len
    var finf = s.fl & T_FIN != 0
    let off = t.rcv_nxt -% s.seq
    if off != 0 {
        let span = len as u32 + if finf { 1 } else { 0 }
        if before(t.rcv_nxt, s.seq) {
            if span > 0 {
                set(t, F_ACK_NOW)
            }
            if (s.seq -% t.rcv_nxt) > room as u32 {
                set(t, F_ACK_NOW)
                STATS.drop_tcp +%= 1
                return 0
            }
            len = 0
            finf = false
        } else if off >= span {
            // wholly before the next byte expected: a duplicate
            set(t, F_ACK_NOW)
            if t.state == TIME_WAIT {
                timer_start(t, now +% TIME_WAIT_MS)
            }
            STATS.drop_tcp +%= 1
            return 0
        } else if off as usize >= len {
            // only its FIN is new
            data += len
            len = 0
        } else {
            data += off as usize
            len -= off as usize
        }
    }
    if s.fl & T_ACK == 0 {
        STATS.drop_tcp +%= 1
        return 0
    }
    // The acknowledgment.
    if t.state == SYN_RCVD {
        if !before(t.snd_una, s.ack) || before(t.snd_max, s.ack) {
            return tcp_refuse(f, s, out)
        }
        t.state = ESTABLISHED
        t.snd_una = s.ack
        t.snd_wnd = s.wnd
        t.snd_wl1 = s.seq
        t.snd_wl2 = s.ack
        t.retries = 0
        if has(t, F_RTT) {
            rtt_sample(t, now -% t.rtt_at)
        }
        clr(t, F_TIMER | F_RTT)
        if t.listener != 0 && !has(t, F_OWNED) {
            set(t, F_ACCEPT)
            let l = &mut LISTEN[t.listener as usize - 1]
            let w = l.aw
            l.aw = 0
            event.wake_set(w)
        }
        wake(t)
    } else {
        if before(t.snd_max, s.ack) {
            // an ACK of what was never sent
            set(t, F_ACK_NOW)
            STATS.drop_tcp +%= 1
            return 0
        }
        if before(t.snd_una, s.ack) {
            let acked = (s.ack -% t.snd_una) as usize
            var bytes = acked
            var fin_acked = false
            if bytes > t.tx_len as usize {
                // one more than the data: this end's FIN
                bytes = t.tx_len as usize
                fin_acked = has(t, F_FIN)
            }
            t.tx_head = ((t.tx_head as usize + bytes) % mem.TX) as u16
            t.tx_len -= bytes as u16
            t.snd_una = s.ack
            if before(t.snd_nxt, s.ack) {
                t.snd_nxt = s.ack
            }
            t.retries = 0
            if has(t, F_RTT) && before(t.rtt_seq, s.ack) {
                clr(t, F_RTT)
                rtt_sample(t, now -% t.rtt_at)
            } else {
                t.rto = rto_of(t)
            }
            if !has(t, F_PERSIST) {
                if t.snd_una == t.snd_max {
                    clr(t, F_TIMER)
                } else {
                    timer_start(t, now +% t.rto as u32)
                }
            }
            let w = t.txw
            t.txw = 0
            event.wake_set(w)
            if fin_acked {
                if t.state == FIN_WAIT_1 {
                    t.state = FIN_WAIT_2
                    if !has(t, F_OWNED) {
                        timer_start(t, now +% FIN_WAIT_MS)
                    }
                } else if t.state == CLOSING {
                    t.state = TIME_WAIT
                    timer_start(t, now +% TIME_WAIT_MS)
                } else if t.state == LAST_ACK {
                    tcp_drop(i, E_NONE)
                    return 0
                }
            }
        }
        // the window (RFC 9293 §3.10.7.4: only a segment not older than
        // the one that set it)
        if before(t.snd_wl1, s.seq) || (t.snd_wl1 == s.seq && !before(s.ack, t.snd_wl2)) {
            t.snd_wnd = s.wnd
            t.snd_wl1 = s.seq
            t.snd_wl2 = s.ack
            if s.wnd != 0 && has(t, F_PERSIST) {
                // the window is open again: on from the oldest byte the
                // peer has not taken, a probe's byte included
                clr(t, F_PERSIST | F_PROBE)
                t.snd_nxt = t.snd_una
                t.rto = rto_of(t)
                if t.snd_una == t.snd_max {
                    clr(t, F_TIMER)
                } else {
                    timer_start(t, now +% t.rto as u32)
                }
            }
        }
    }
    // The data.
    if len > 0 {
        if t.state == ESTABLISHED || t.state == FIN_WAIT_1 || t.state == FIN_WAIT_2 {
            if !has(t, F_OWNED | F_ACCEPT) {
                // this end closed and nobody will read it (RFC 1122 §4.2.2.13)
                tcp_abort(i)
                return 0
            }
            let take = if len < room { len } else { room }
            let ring = mem.rx(i)
            var at = (t.rx_head as usize + t.rx_len as usize) % mem.RX
            var k: usize = 0
            while k < take {
                ring[at] = f[data + k]
                at += 1
                if at == mem.RX { at = 0 }
                k += 1
            }
            t.rx_len += take as u16
            t.rcv_nxt = t.rcv_nxt +% take as u32
            if take < len {
                // the rest did not fit: it is not acknowledged, nor is a FIN behind it
                finf = false
                set(t, F_ACK_NOW)
            } else if has(t, F_DACK) {
                // the second segment since the last ACK (RFC 1122 §4.2.3.2)
                set(t, F_ACK_NOW)
            } else if !has(t, F_ACK_NOW) {
                set(t, F_DACK)
                t.dack = now +% DELACK
            }
            if take > 0 {
                let w = t.rxw
                t.rxw = 0
                event.wake_set(w)
            }
        } else {
            // data after the peer's FIN
            finf = false
            set(t, F_ACK_NOW)
        }
    }
    // The FIN, once: after it nothing of the peer's is new.
    if finf && (t.state == ESTABLISHED || t.state == FIN_WAIT_1 || t.state == FIN_WAIT_2) {
        t.rcv_nxt = t.rcv_nxt +% 1
        set(t, F_ACK_NOW)
        if t.state == ESTABLISHED {
            t.state = CLOSE_WAIT
        } else if t.state == FIN_WAIT_1 {
            t.state = CLOSING
        } else if t.state == FIN_WAIT_2 {
            t.state = TIME_WAIT
            timer_start(t, now +% TIME_WAIT_MS)
        }
        wake(t)
    }
    0
}
