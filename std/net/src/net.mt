// std.net: Mote's own TCP/IP stack (docs/net.md). Ethernet framing, ARP
// with a small cache, IPv4 without fragments or options, ICMP echo, UDP,
// TCP and a DHCP client, over one trait, hal.traits.NetDevice.
//
//     net.init([0x02, 0, 0, 0, 0, 1])
//     net.dhcp()                                   // or net.set_addr(…)
//     let _ = spawn net.run(dev)                   // the stack's task owns the device
//     let l = net.listen(7, 16).unwrap()
//     loop {
//         var s = await l.accept()
//         let n = await s.read(&mut buf)           // into the caller's buffer
//         await s.write_all(&buf[0..n])            // from the caller's buffer
//         s.close()
//     }
//
// The stack is two layers. The core (this file's input, output and poll,
// with arp.mt, ip.mt, udp.mt, tcp.mt, dhcp.mt) is plain functions over
// statics: a frame in, at most one frame out, the time as an argument,
// nothing awaited. The task (run) is the loop around it: it owns the
// device, feeds the core every frame the device receives, sends what the
// core has to send, and sleeps until a frame, the core's next deadline,
// or a handle's kick. The handles (sock.mt) are what other tasks hold;
// they copy bytes between the caller's buffer and a connection's ring and
// wait on that connection's waiter sets.
//
// All memory is static: the frame buffers and tables here, and per TCP
// connection what net.mem holds, sized by `[memory] net` (docs/net.md §3).

use exec.event
use exec.full.{Signal, timeout_wait}
use hal.traits.NetDevice
use net.mem

// A package of the standard library at Tier 2 (mote.toml beside src/
// says so, and the manifest pass checks it against the part). The stack
// waits on the full executor, which a part without data stacks does not
// run: there the `use` is the error, before anything else is looked at.
pub const REQUIRES: Str = "datastacks"

// An IPv4 address is a u32 in the order it is written: 192.168.1.2 is
// 0xC0A8_0102.
pub fn ip(a: u8, b: u8, c: u8, d: u8) -> u32 {
    ((a as u32) << 24) | ((b as u32) << 16) | ((c as u32) << 8) | d as u32
}

// Why an operation of a handle did not do what it was asked.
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

// What the stack counted (each wraps at 65535): frames in and out, and
// the frames dropped, by the layer that dropped them.
pub struct Stats {
    pub rx: u16,
    pub tx: u16,
    pub drop_eth: u16,     // too short, not for this station, an EtherType it has no use for
    pub drop_arp: u16,     // not Ethernet/IPv4 ARP, or malformed
    pub drop_ip: u16,      // a bad header, options, a fragment, not this host's address
    pub drop_sum: u16,     // a checksum that does not hold (IPv4, ICMP, UDP, TCP)
    pub drop_icmp: u16,    // malformed, or not an echo request
    pub drop_udp: u16,     // malformed, no socket on the port, or the socket's queue full
    pub drop_tcp: u16,     // malformed, or a segment no connection has a use for
    pub drop_syn: u16,     // a SYN a listener had no room for
    pub drop_dhcp: u16,    // a DHCP message that is not an answer to this client
    pub resets: u16,       // RST segments sent
}

static var STATS: Stats = Stats {
    rx: 0, tx: 0, drop_eth: 0, drop_arp: 0, drop_ip: 0, drop_sum: 0, drop_icmp: 0, drop_udp: 0,
    drop_tcp: 0, drop_syn: 0, drop_dhcp: 0, resets: 0,
}

pub fn stats() -> Stats { STATS }

// The station and the host: set by init, set_addr and the DHCP client.
static var MAC: [u8; 6] = [0; 6]
static var ADDR: u32 = 0
static var MASK: u32 = 0
static var GATEWAY: u32 = 0
static var DNS: u32 = 0
static var IP_ID: u16 = 0

// A xorshift generator for what should not be guessed or collide: initial
// sequence numbers, ephemeral ports, the DHCP transaction. Seeded from
// the MAC; a program with entropy adds it with seed().
static var RNG: u32 = 0x2545_F491

fn random() -> u32 {
    var x = RNG
    x = x ^ (x << 13)
    x = x ^ (x >> 17)
    x = x ^ (x << 5)
    RNG = x
    x
}

// Mixes v into the generator.
pub fn seed(v: u32) {
    RNG = RNG ^ v
    if RNG == 0 {
        RNG = 0x2545_F491
    }
    let _ = random()
}

// The frames: one received, one to send. The task's, and service()'s.
static var RXF: [u8; ..1514] = []
static var TXF: [u8; ..1514] = []

// A handle did something the task must act on. A Signal latches, so a
// kick between the task's last look and its sleep is not lost.
static KICK: Signal<u8> = Signal.new()

fn kick() { KICK.signal(1) }

// Tasks waiting for an address (up()).
static var UPW: u32 = 0

// The stack's station address. Before anything else.
pub fn init(mac: [u8; 6]) {
    MAC = mac
    seed(get32(&MAC, 2) ^ ((MAC[0] as u32) << 8) ^ MAC[1] as u32)
}

// A fixed address: the host's, its network mask and the gateway (0: none,
// only the local network is reached). Turns the DHCP client off.
pub fn set_addr(addr: u32, mask: u32, gateway: u32) {
    DHCP.state = D_OFF
    configure(addr, mask, gateway)
}

fn configure(addr: u32, mask: u32, gateway: u32) {
    ADDR = addr
    MASK = mask
    GATEWAY = gateway
    if addr != 0 {
        let w = UPW
        UPW = 0
        event.wake_set(w)
    }
}

// The host's address (0: none yet), mask, gateway, and the name server a
// DHCP lease named.
pub fn addr() -> u32 { ADDR }

pub fn mask() -> u32 { MASK }

pub fn gateway() -> u32 { GATEWAY }

pub fn dns() -> u32 { DNS }

pub fn mac() -> [u8; 6] { MAC }

// Waits until the host has an address, and gives it.
pub async fn up() -> u32 {
    loop {
        UPW = UPW | event.me()
        if ADDR != 0 {
            return ADDR
        }
        await event.pending()
    }
}

// Whether a is before b in time or sequence space (both wrap).
fn before(a: u32, b: u32) -> bool { ((a -% b) as i32) < 0 }

// ms from now until the deadline `at` (0 when it has come), and the
// smaller of two waits.
fn until(at: u32, now: u32) -> u32 { if before(now, at) { at -% now } else { 0 } }

fn sooner(a: u32, b: u32) -> u32 { if a < b { a } else { b } }

// The longest the task sleeps: its clock is made of the executor's
// ticks, which wrap (71 minutes of a 1 µs count), so it looks at least
// this often.
const IDLE_MS: u32 = 30_000

// ---- the core ---------------------------------------------------------------

// One received frame. What it changes (a connection's state, a socket's
// queue, the ARP cache) is in the statics; a reply that needs nothing but
// the frame (an ARP reply, an echo reply, a reset for a segment no
// connection wants) is written to out, and its length returned, 0 for
// none. Everything else the frame makes the stack send comes from
// output(). Whatever the bytes are, this returns: a frame it cannot use
// is counted in stats() and dropped.
pub fn input(frame: &[u8], now: u32, out: &mut [u8; ..1514]) -> usize {
    out.clear()
    STATS.rx +%= 1
    if frame.len() < ETH_HDR || frame.len() > 1514 {
        STATS.drop_eth +%= 1
        return 0
    }
    // for this station, or for all (a multicast group is nobody here)
    var mine = true
    var all = true
    var i: usize = 0
    while i < 6 {
        if frame[i] != MAC[i] { mine = false }
        if frame[i] != 0xFF { all = false }
        i += 1
    }
    if !mine && !all {
        STATS.drop_eth +%= 1
        return 0
    }
    let ty = get16(frame, 12)
    if ty == ETH_ARP {
        return arp_input(frame, now, out)
    }
    if ty == ETH_IP {
        return ip_input(frame, now, out, mine)
    }
    STATS.drop_eth +%= 1
    0
}

// The next frame the stack has to send, written to out; its length, or 0
// when there is none now. Called until it gives 0: ARP requests first,
// then the DHCP client's message, a datagram, and the connections in
// turn, one segment each, so none starves the others.
pub fn output(now: u32, out: &mut [u8; ..1514]) -> usize {
    out.clear()
    var n = arp_output(now, out)
    if n > 0 { return n }
    n = dhcp_output(now, out)
    if n > 0 { return n }
    n = udp_output(now, out)
    if n > 0 { return n }
    n = tcp_output_any(now, out)
    if n > 0 { return n }
    // what found no station for its packet just now asked for one
    arp_output(now, out)
}

// Runs every timer that is due at `now`, and gives the ms until the next
// one (at most IDLE_MS). What a timer makes the stack send comes from
// output().
pub fn poll(now: u32) -> u32 {
    var wait = IDLE_MS
    wait = sooner(wait, arp_poll(now))
    wait = sooner(wait, dhcp_poll(now))
    wait = sooner(wait, udp_poll(now))
    wait = sooner(wait, tcp_poll(now))
    wait
}

// ---- the task ---------------------------------------------------------------

// The stack's clock in ms, from the executor's ticks: the ticks since the
// last look, whole ms added, the rest kept.
static var CLOCK_MS: u32 = 0
static var CLOCK_TICKS: u32 = 0
static var CLOCK_REST: u32 = 0

fn clock() -> u32 {
    let per = event.ticks_of(1.ms())
    let tpm: u32 = if per > 1 { (per - 1) as u32 } else { 1 }
    let t = event.now()
    let d = (t -% CLOCK_TICKS) +% CLOCK_REST
    CLOCK_TICKS = t
    CLOCK_MS +%= d / tpm
    CLOCK_REST = d % tpm
    CLOCK_MS
}

// The stack's time in ms since run() started, as of the task's last turn
// (it wraps after 49 days).
pub fn now() -> u32 { CLOCK_MS }

// Sends everything the stack has to send at `now`, after running the
// timers that are due; the ms until the next timer, those that sending
// started among them.
async fn drain<D: NetDevice>(dev: &mut D, now: u32) -> u32 {
    let _ = poll(now)
    loop {
        let n = output(now, &mut TXF)
        if n == 0 { break }
        await dev.send(&TXF)
    }
    poll(now)
}

// The frame in RXF through the core, and its reply out.
async fn deliver<D: NetDevice>(dev: &mut D, now: u32) {
    let n = input(&RXF, now, &mut TXF)
    if n > 0 {
        await dev.send(&TXF)
    }
}

// The stack for a caller that is its own clock (a test under `mote test`,
// where no executor runs): receives `frames` frames from the device,
// which must have them, each through the core at time `now`, then runs
// the timers and sends what there is to send. With a device whose send
// and recv complete at once, `.block()` on it is a plain call.
pub async fn service<D: NetDevice>(dev: &mut D, now: u32, frames: usize) {
    CLOCK_MS = now
    var k: usize = 0
    while k < frames {
        let _ = await dev.recv(&mut RXF)
        await deliver(dev, now)
        k += 1
    }
    let _ = await drain(dev, now)
}

enum Woke { Frame, Time, Kick }

// The stack's task: spawn it once, with the device, which it owns from
// then on. It never returns.
//
// recv is cancelled whenever a timer or a kick comes first, so a device's
// recv must be safe to cancel: a frame is handed over whole or stays with
// the device (docs/net.md §4).
pub async fn run<D: NetDevice>(var dev: D) {
    CLOCK_TICKS = event.now()
    loop {
        let wait = await drain(&mut dev, clock())
        let w: Woke = select {
            _ = dev.recv(&mut RXF) => Woke.Frame,
            _ = timeout_wait(wait.ms()) => Woke.Time,
            _ = KICK.wait() => Woke.Kick,
        }
        match w {
            Woke.Frame => await deliver(&mut dev, clock()),
            Woke.Time => {}
            Woke.Kick => {}
        }
    }
}
