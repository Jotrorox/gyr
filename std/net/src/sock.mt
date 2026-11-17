// The handles other tasks hold (docs/net.md §9): TcpListener, TcpStream
// (Udp is in udp.mt). A handle is the index of its slot. A TcpStream is
// affine: a connection is one of few, so it is given back on every path,
// with close() or abort(). Reading into and writing
// from the caller's fixed buffer are the basic operations: bytes are
// copied between that buffer and the connection's ring by the calling
// task, and the stack's task is kicked to send or to open the window.
// Each waiting form registers the task in the connection's waiter set
// before it tries, so what changes after the try wakes it.

use exec.event
use net.mem

// A port accepting connections. Not affine: a listener is opened for the
// program's life; stop() gives the port back.
pub struct TcpListener {
    i: u8,
}

// One end of a TCP connection.
pub affine struct TcpStream {
    i: u8,
}

fn error_of(e: u8) -> Error {
    if e == E_REFUSED {
        Error.Refused
    } else if e == E_TIMEOUT {
        Error.Timeout
    } else {
        Error.Reset
    }
}

// ---- listeners --------------------------------------------------------------

// Accepts connections to `port`. At most `limit` connections of this
// listener exist at a time, from a peer's SYN until the connection is
// over, accepted or not; a SYN beyond that is not answered (the peer
// sends it again).
pub fn listen(port: u16, limit: u8) -> Result<TcpListener, Error> {
    if port == 0 || tcp_port_in_use(port) {
        return Err(Error.InUse)
    }
    var i: usize = 0
    while i < LISTENERS {
        if LISTEN[i].port == 0 {
            LISTEN[i] = Listen { port: port, limit: limit, aw: 0 }
            return Ok(TcpListener { i: i as u8 })
        }
        i += 1
    }
    Err(Error.NoSlots)
}

// An established connection nobody has accepted yet, if there is one.
pub fn try_accept(l: &mut TcpListener) -> Option<TcpStream> {
    var i: usize = 0
    while i < mem.CONNECTIONS {
        let t = mem.tcb(i)
        if has(t, F_ACCEPT) && t.listener == l.i + 1 {
            clr(t, F_ACCEPT)
            set(t, F_OWNED)
            return Some(TcpStream { i: i as u8 })
        }
        i += 1
    }
    None
}

// Waits for a connection.
pub async fn accept(l: &mut TcpListener) -> TcpStream {
    loop {
        let s = &mut LISTEN[l.i as usize]
        s.aw = s.aw | event.me()
        if let Some(c) = try_accept(l) {
            return c
        }
        await event.pending()
    }
}

// Stops listening. Connections not yet accepted are reset; accepted ones
// go on.
pub fn stop(l: TcpListener) {
    let i = l.i
    var k: usize = 0
    while k < mem.CONNECTIONS {
        let t = mem.tcb(k)
        if t.listener == i + 1 {
            t.listener = 0
            if !has(t, F_OWNED) && !slot_free(t) {
                tcp_abort(k)
            }
        }
        k += 1
    }
    let w = LISTEN[i as usize].aw
    LISTEN[i as usize] = Listen { port: 0, limit: 0, aw: 0 }
    event.wake_set(w)
    kick()
}

// ---- connecting -------------------------------------------------------------

// Starts a connection to addr:port from a free local port and gives its
// stream at once, in SYN-SENT: established() says when it is open, and
// reads and writes say Again until then.
pub fn try_connect(addr: u32, port: u16) -> Result<TcpStream, Error> {
    if ADDR == 0 {
        return Err(Error.NoRoute)
    }
    let i = tcp_slot(false)
    if i == mem.CONNECTIONS {
        return Err(Error.NoSlots)
    }
    var p = 49152 + (random() & 0x3FFF) as u16
    while tcp_port_in_use(p) {
        p = 49152 + (random() & 0x3FFF) as u16
    }
    let t = mem.tcb(i)
    t.state = SYN_SENT
    t.flags = F_OWNED
    t.lport = p
    t.rport = port
    t.raddr = addr
    let iss = random()
    t.snd_una = iss
    t.snd_nxt = iss
    t.snd_max = iss
    t.mss = MSS_DEFAULT
    t.rto = RTO_INIT as u16
    kick()
    Ok(TcpStream { i: i as u8 })
}

// Opens a connection to addr:port: waits until it is established, or
// says why it is not (Refused, Timeout, NoSlots, NoRoute).
pub async fn connect(addr: u32, port: u16) -> Result<TcpStream, Error> {
    let s = try_connect(addr, port)?
    loop {
        let t = mem.tcb(s.i as usize)
        t.txw = t.txw | event.me()
        if t.state == CLOSED {
            let e = error_of(t.err)
            s.close()
            return Err(e)
        }
        if t.state != SYN_SENT && t.state != SYN_RCVD {
            return Ok(s)
        }
        await event.pending()
    }
}

// ---- streams ----------------------------------------------------------------

// Whether the connection is open in both directions or was (false while
// the handshake runs).
pub fn established(s: &TcpStream) -> bool {
    let t = mem.tcb(s.i as usize)
    t.state >= ESTABLISHED
}

// The connection's state: net.CLOSED … net.TIME_WAIT (docs/net.md §8).
pub fn state(s: &TcpStream) -> u8 { mem.tcb(s.i as usize).state }

// The connections that exist: every slot that is not free, whatever its
// state, of [memory] net's connections.
pub fn in_use() -> usize {
    var n: usize = 0
    var i: usize = 0
    while i < mem.CONNECTIONS {
        if !slot_free(mem.tcb(i)) { n += 1 }
        i += 1
    }
    n
}

// The peer's address and port, and this end's port.
pub fn peer_addr(s: &TcpStream) -> u32 { mem.tcb(s.i as usize).raddr }

pub fn peer_port(s: &TcpStream) -> u16 { mem.tcb(s.i as usize).rport }

pub fn local_port(s: &TcpStream) -> u16 { mem.tcb(s.i as usize).lport }

// Bytes received and not yet read, and room in the send buffer.
pub fn readable(s: &TcpStream) -> usize { mem.tcb(s.i as usize).rx_len as usize }

pub fn writable(s: &TcpStream) -> usize { mem.TX - mem.tcb(s.i as usize).tx_len as usize }

// Nagle's algorithm (RFC 896), off unless turned on: with it, less than a
// full segment is not sent while earlier data is unacknowledged.
pub fn set_nagle(s: &mut TcpStream, on: bool) {
    let t = mem.tcb(s.i as usize)
    if on { set(t, F_NAGLE) } else { clr(t, F_NAGLE) }
}

// Copies what has been received into buf, as much as fits: Ok(n) with n
// above 0; Ok(0) when the peer has closed and everything was read;
// Err(Again) when nothing is there yet; the connection's error when it
// ended badly.
pub fn try_read(s: &mut TcpStream, buf: &mut [u8]) -> Result<usize, Error> {
    let i = s.i as usize
    let t = mem.tcb(i)
    if t.rx_len == 0 {
        if t.state == CLOSED && t.err != E_NONE {
            return Err(error_of(t.err))
        }
        if t.state == CLOSED || t.state == CLOSE_WAIT || t.state == CLOSING || t.state == LAST_ACK ||
            t.state == TIME_WAIT {
            return Ok(0)
        }
        return Err(Error.Again)
    }
    let ring = mem.rx(i)
    var n = t.rx_len as usize
    if n > buf.len() { n = buf.len() }
    var at = t.rx_head as usize
    var k: usize = 0
    while k < n {
        buf[k] = ring[at]
        at += 1
        if at == mem.RX { at = 0 }
        k += 1
    }
    t.rx_head = at as u16
    t.rx_len -= n as u16
    if t.state != CLOSED && window_opened(t) {
        set(t, F_ACK_NOW)
        kick()
    }
    Ok(n)
}

// Reads into the caller's buffer: waits until bytes are there, and gives
// how many were copied; Ok(0) is the end of the peer's data.
pub async fn read(s: &mut TcpStream, buf: &mut [u8]) -> Result<usize, Error> {
    loop {
        let t = mem.tcb(s.i as usize)
        t.rxw = t.rxw | event.me()
        match try_read(s, buf) {
            Err(Error.Again) => {}
            r => return r,
        }
        await event.pending()
    }
}

// Copies as much of data as the send buffer has room for and gives how
// much: Err(Again) when there is no room (or the handshake still runs),
// Err(Closed) after shutdown, the connection's error when it ended.
pub fn try_write(s: &mut TcpStream, data: &[u8]) -> Result<usize, Error> {
    let i = s.i as usize
    let t = mem.tcb(i)
    if t.state == CLOSED {
        return Err(if t.err != E_NONE { error_of(t.err) } else { Error.Closed })
    }
    if t.state == SYN_SENT || t.state == SYN_RCVD {
        return Err(Error.Again)
    }
    if has(t, F_FIN) || (t.state != ESTABLISHED && t.state != CLOSE_WAIT) {
        return Err(Error.Closed)
    }
    var n = mem.TX - t.tx_len as usize
    if n > data.len() { n = data.len() }
    if n == 0 {
        return if data.len() == 0 { Ok(0) } else { Err(Error.Again) }
    }
    let ring = mem.tx(i)
    var at = (t.tx_head as usize + t.tx_len as usize) % mem.TX
    var k: usize = 0
    while k < n {
        ring[at] = data[k]
        at += 1
        if at == mem.TX { at = 0 }
        k += 1
    }
    t.tx_len += n as u16
    kick()
    Ok(n)
}

// Writes from the caller's buffer: waits for room, copies what fits and
// gives how much (at least one byte of a buffer that has any).
pub async fn write_some(s: &mut TcpStream, data: &[u8]) -> Result<usize, Error> {
    loop {
        let t = mem.tcb(s.i as usize)
        t.txw = t.txw | event.me()
        match try_write(s, data) {
            Err(Error.Again) => {}
            r => return r,
        }
        await event.pending()
    }
}

// Writes all of data, waiting for room as often as it takes: std.stream's
// write (docs/http.md §2), which std.http calls with whole responses.
pub async fn write(s: &mut TcpStream, data: &[u8]) -> Result<(), Error> {
    var done: usize = 0
    while done < data.len() {
        done += (await s.write_some(&data[done..]))?
    }
    Ok(())
}

// The same, by its older name (its own loop: a wrapper would be one more
// state machine in every program that calls it).
pub async fn write_all(s: &mut TcpStream, data: &[u8]) -> Result<(), Error> {
    var done: usize = 0
    while done < data.len() {
        done += (await s.write_some(&data[done..]))?
    }
    Ok(())
}

// Waits until the peer has acknowledged everything written.
pub async fn flush(s: &mut TcpStream) -> Result<(), Error> {
    loop {
        let t = mem.tcb(s.i as usize)
        t.txw = t.txw | event.me()
        if t.state == CLOSED && t.err != E_NONE {
            return Err(error_of(t.err))
        }
        if t.tx_len == 0 {
            return Ok(())
        }
        await event.pending()
    }
}

// Closes this end's direction: a FIN follows what was written. Reading
// goes on until the peer closes.
pub fn shutdown(s: &mut TcpStream) {
    let t = mem.tcb(s.i as usize)
    if t.state == SYN_RCVD || t.state == ESTABLISHED || t.state == CLOSE_WAIT {
        set(t, F_FIN)
        kick()
    }
}

// Gives the stream back. What was written is still sent, then a FIN, and
// the stack ends the connection on its own; a connection with data
// received that nobody read, or that receives more, is reset instead
// (RFC 1122 §4.2.2.13).
pub fn close(s: TcpStream) {
    let TcpStream { i } = s
    let k = i as usize
    let t = mem.tcb(k)
    clr(t, F_OWNED)
    if t.state == CLOSED {
        if t.flags == 0 {
            mem.clear(k)
        }
        return
    }
    if t.state == SYN_SENT || t.rx_len > 0 {
        tcp_abort(k)
        kick()
        return
    }
    if t.state == SYN_RCVD || t.state == ESTABLISHED || t.state == CLOSE_WAIT {
        set(t, F_FIN)
    }
    kick()
}

// Gives the stream back and resets the connection.
pub fn abort(s: TcpStream) {
    let TcpStream { i } = s
    let k = i as usize
    clr(mem.tcb(k), F_OWNED)
    tcp_abort(k)
    kick()
}
