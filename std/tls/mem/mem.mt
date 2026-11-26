// std.tls's memory (docs/tls.md §7): everything std.tls keeps once per
// connection. Every static of this module is an array of CONNECTIONS
// elements and nothing else lives here, so `mote size` prints TLS's RAM
// per connection on a line of its own: this module's bytes divided by
// CONNECTIONS (as net.mem's are, docs/net.md §3).
//
//     [memory]
//     tls = { connections = 4 }
//
// The constant below is the value without mote.toml; the compiler puts
// mote.toml's in its place.
// TLS connections that exist at a time, as server and as client (1 to 64).
pub const CONNECTIONS: usize = 2

// The receive buffer: the largest record a peer may send, its header and
// 2^14 bytes of plaintext with 256 of expansion (RFC 8446 §5.2). A peer
// is not asked for smaller records (max_fragment_length and
// record_size_limit are not sent), so it must hold one whole.
pub const RX: usize = 16645

// The plaintext of one record sent: a write longer than this is cut into
// records of it. The send buffer is that, the header, the content type
// and the tag.
pub const TX_PLAIN: usize = 2048
pub const TX: usize = TX_PLAIN + 22

// One direction's protection: the traffic secret it came from (for a
// KeyUpdate), its ChaCha20-Poly1305 key, its IV and the sequence number
// of its next record (RFC 8446 §5.3).
pub struct Cipher {
    pub secret: [u8; 32],
    pub key: [u8; 32],
    pub iv: [u8; 12],
    pub seq: u64,
    pub on: bool,           // false: records go in the clear (before ServerHello)
}

// A SHA-256 under way, the transcript's (tls's th_* functions run
// std.crypto.sha256's compression over it).
pub struct Hash {
    pub h: [u32; 8],
    pub buf: [u8; 64],
    pub fill: u32,
    pub len: u32,
}

// A connection's state beside its buffers.
pub struct State {
    pub used: bool,
    pub rd: Cipher,
    pub wr: Cipher,
    pub transcript: Hash,            // the handshake so far (RFC 8446 §4.4.1)
    pub ctype: u8,                   // the content type of the plaintext in rx
    pub at: usize,                   // rx[at..end] is plaintext not yet taken
    pub end: usize,
    pub fill: usize,                 // tx[5..5 + fill] is plaintext not yet sent
    pub wtype: u8,                   // its content type
    pub eof: bool,                   // close_notify came: reads give Ok(0)
    pub broken: bool,                // a fatal error: reads and writes fail
    pub alert: u8,                   // the alert that ended it, sent or received
}

pub static var STATE: [State; CONNECTIONS] = [State {
    used: false,
    rd: Cipher { secret: [0; 32], key: [0; 32], iv: [0; 12], seq: 0, on: false },
    wr: Cipher { secret: [0; 32], key: [0; 32], iv: [0; 12], seq: 0, on: false },
    transcript: Hash { h: [0; 8], buf: [0; 64], fill: 0, len: 0 },
    ctype: 0,
    at: 0,
    end: 0,
    fill: 0,
    wtype: 0,
    eof: false,
    broken: false,
    alert: 0,
}; CONNECTIONS]

pub static var RXBUF: [[u8; RX]; CONNECTIONS] = [[0; RX]; CONNECTIONS]
pub static var TXBUF: [[u8; TX]; CONNECTIONS] = [[0; TX]; CONNECTIONS]
