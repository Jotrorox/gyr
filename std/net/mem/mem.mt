// std.net's memory (docs/net.md §3): what `[memory] net` of mote.toml
// sizes, and everything the stack keeps once per TCP connection. Every
// static of this module is an array of CONNECTIONS elements and nothing
// else lives here, so `mote size` prints the stack's RAM as one number
// plus a per-connection number: this module's bytes divided by
// CONNECTIONS are the second, the statics of `net` the first.
//
//     [memory]
//     net = { connections = 16, rx = "536 B", tx = "536 B" }
//
// The constants below are the values without mote.toml; the compiler
// puts mote.toml's in their place (as it does `[std] tick`).

// TCP connections that exist at a time, in every state (1 to 128).
pub const CONNECTIONS: usize = 4

// A connection's receive buffer, which is its largest window, and its
// send buffer: bytes not yet acknowledged and bytes not yet sent
// (64 to 16384 each).
pub const RX: usize = 536
pub const TX: usize = 536

// UDP sockets (1 to 8), and each socket's receive queue in bytes, which
// is also the largest datagram sent or received (64 to 1472).
pub const SOCKETS: usize = 2
pub const UDP: usize = 512

// A connection (RFC 9293 §3.3.1's transmission control block). The state
// machine is net's (tcp.mt); the fields are public so that it can be.
pub struct Tcb {
    pub state: u8,       // tcp.mt's CLOSED … TIME_WAIT
    pub flags: u16,      // tcp.mt's F_*
    pub err: u8,         // why it closed: tcp.mt's E_*
    pub listener: u8,    // the listener it came in on, plus one; 0: connect()
    pub retries: u8,     // retransmissions of the segment at snd_una
    pub lport: u16,
    pub rport: u16,
    pub raddr: u32,
    pub snd_una: u32,    // oldest sequence number not acknowledged
    pub snd_nxt: u32,    // next to send
    pub snd_max: u32,    // highest sent so far (snd_nxt goes back on a timeout)
    pub snd_wnd: u16,    // the peer's window
    pub snd_wl1: u32,    // segment sequence number of the last window update
    pub snd_wl2: u32,    // segment acknowledgment number of the last window update
    pub rcv_nxt: u32,    // next sequence number expected
    pub rcv_adv: u32,    // right edge of the window last advertised
    pub mss: u16,        // the largest segment sent to the peer
    pub tx_head: u16,    // where snd_una's byte is in the send ring
    pub tx_len: u16,     // bytes in the send ring: unacknowledged, then unsent
    pub rx_head: u16,    // where the first unread byte is in the receive ring
    pub rx_len: u16,     // bytes received and not yet read
    pub rto: u16,        // retransmission timeout in ms
    pub srtt: u16,       // smoothed round-trip time in ms; 0: no sample yet
    pub rttvar: u16,     // round-trip time variation in ms
    pub rtt_seq: u32,    // the sequence number being timed
    pub rtt_at: u32,     // when it was sent
    pub timer: u32,      // the one timer's deadline in ms (retransmit, persist, TIME-WAIT)
    pub dack: u32,       // the delayed ACK's deadline in ms
    pub rxw: u32,        // tasks waiting to read
    pub txw: u32,        // tasks waiting to write, or for the state to change
}

const FREE: Tcb = Tcb {
    state: 0, flags: 0, err: 0, listener: 0, retries: 0, lport: 0, rport: 0, raddr: 0,
    snd_una: 0, snd_nxt: 0, snd_max: 0, snd_wnd: 0, snd_wl1: 0, snd_wl2: 0, rcv_nxt: 0,
    rcv_adv: 0, mss: 0, tx_head: 0, tx_len: 0, rx_head: 0, rx_len: 0, rto: 0, srtt: 0,
    rttvar: 0, rtt_seq: 0, rtt_at: 0, timer: 0, dack: 0, rxw: 0, txw: 0,
}

static var TCBS: [Tcb; CONNECTIONS] = [FREE; CONNECTIONS]
static var RXB: [u8; CONNECTIONS * RX] = [0; CONNECTIONS * RX]
static var TXB: [u8; CONNECTIONS * TX] = [0; CONNECTIONS * TX]

// Connection i (below CONNECTIONS), and its two rings.
pub fn tcb(i: usize) -> &mut Tcb { &mut TCBS[i] }

pub fn rx(i: usize) -> &mut [u8] { &mut RXB[i * RX..(i + 1) * RX] }

pub fn tx(i: usize) -> &mut [u8] { &mut TXB[i * TX..(i + 1) * TX] }

// Connection i as it is before it is used.
pub fn clear(i: usize) { TCBS[i] = FREE }
