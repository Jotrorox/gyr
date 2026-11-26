// std.net on a host (docs/net.md §14): the Tier 3 implementation of the
// handles, over the OS's own TCP/IP stack through std.os's sockets, so a
// program written against std.net — std.http's server among them — builds
// for a host unchanged. The handles are the stack's names and types
// (sock.host.mt, udp.host.mt); what a part's stack does itself (ARP, IPv4,
// TCP's state machine, the DHCP client, the task that owns the device) is
// the OS's here, so its files have host stand-ins with nothing in them.
//
//     let l = net.listen(8080, 16).unwrap()
//     loop {
//         var s = await l.accept()
//         let n = (await s.read(&mut buf)).unwrap()
//         ...
//         s.close()
//     }
//
// The host's address is 127.0.0.1 until set_addr says otherwise: up()
// gives it at once; a listener listens on every address of the machine.

use os.sys

// As on a part (net.mt): the handles wait on the full executor.
pub const REQUIRES: Str = "datastacks"

// An IPv4 address is a u32 in the order it is written: 192.168.1.2 is
// 0xC0A8_0102.
pub fn ip(a: u8, b: u8, c: u8, d: u8) -> u32 {
    ((a as u32) << 24) | ((b as u32) << 16) | ((c as u32) << 8) | d as u32
}

// Why an operation of a handle did not do what it was asked: net.mt's.
pub enum Error {
    Again,        // nothing to read, or no room to write, right now (the try_ forms)
    Reset,        // the peer reset the connection
    Refused,      // the peer answered the SYN with a reset
    Timeout,      // the peer stopped acknowledging
    Closed,       // this end has closed already, or the socket is not open
    NoSlots,      // every connection, listener or socket is in use
    InUse,        // the port is taken
    TooLong,      // a datagram larger than [memory] net's udp
    NoRoute,      // no address yet, or no gateway to the destination
}

// The OS's errno as the handles' Error.
fn error_of(code: i32) -> Error {
    if code == sys.EAGAIN {
        Error.Again
    } else if code == sys.ECONNREFUSED {
        Error.Refused
    } else if code == sys.ETIMEDOUT {
        Error.Timeout
    } else if code == sys.EADDRINUSE {
        Error.InUse
    } else if code == sys.EMFILE {
        Error.NoSlots
    } else if code == sys.EBADF {
        Error.Closed
    } else {
        Error.Reset
    }
}

// What the stack counted: on a host the OS counts, and these stay 0.
pub struct Stats {
    pub rx: u16,
    pub tx: u16,
    pub drop_eth: u16,
    pub drop_arp: u16,
    pub drop_ip: u16,
    pub drop_sum: u16,
    pub drop_icmp: u16,
    pub drop_udp: u16,
    pub drop_tcp: u16,
    pub drop_syn: u16,
    pub drop_dhcp: u16,
    pub resets: u16,
}

pub fn stats() -> Stats {
    Stats {
        rx: 0, tx: 0, drop_eth: 0, drop_arp: 0, drop_ip: 0, drop_sum: 0, drop_icmp: 0, drop_udp: 0,
        drop_tcp: 0, drop_syn: 0, drop_dhcp: 0, resets: 0,
    }
}

static var MAC: [u8; 6] = [0; 6]
static var ADDR: u32 = 0x7F00_0001
static var MASK: u32 = 0xFF00_0000
static var GATEWAY: u32 = 0
static var DNS: u32 = 0

// The station address: kept, for mac(); the OS's interfaces have their own.
pub fn init(mac: [u8; 6]) { MAC = mac }

// Entropy for the stack's generator: the OS's stack has its own.
pub fn seed(v: u32) {}

// The host's address as up() and addr() give it.
pub fn set_addr(addr: u32, mask: u32, gateway: u32) {
    ADDR = addr
    MASK = mask
    GATEWAY = gateway
}

pub fn addr() -> u32 { ADDR }

pub fn mask() -> u32 { MASK }

pub fn gateway() -> u32 { GATEWAY }

pub fn dns() -> u32 { DNS }

pub fn mac() -> [u8; 6] { MAC }

// The host has its address already.
pub async fn up() -> u32 { ADDR }

fn ip_bytes(a: u32) -> [u8; 4] { [(a >> 24) as u8, (a >> 16) as u8, (a >> 8) as u8, a as u8] }

fn ip_word(b: [u8; 4]) -> u32 { ip(b[0], b[1], b[2], b[3]) }
