// std.net's TCP handles on a host (docs/net.md §14): sock.mt's names and
// types over std.os's sockets (os.sys, os.wake). A TcpStream owns its
// descriptor, affine, non-blocking; a wait (accept, read, write, connect)
// is in the executor's wake source, so an idle server is asleep. A
// TcpListener is not affine, as on a part: opened for the program's life,
// stop() gives the port back.

use hal.timer
use hal.host.{Fd, fd_from_raw, fd_into_raw}
use os.sys
use os.wake

// A port accepting connections.
pub struct TcpListener {
    fd: i32,
    port: u16,
}

// One end of a TCP connection.
pub affine struct TcpStream {
    fd: Fd,
}

// ---- listeners --------------------------------------------------------------

// Accepts connections to `port`, on every address of the machine, with
// `limit` the backlog of connections not yet accepted. Port 0, or one
// that is taken, is Err(InUse).
pub fn listen(port: u16, limit: u8) -> Result<TcpListener, Error> {
    if port == 0 {
        return Err(Error.InUse)
    }
    let fd = match sys.tcp_socket() {
        Ok(f) => f,
        Err(e) => return Err(error_of(e.code)),
    }
    var sa: [u8; 16] = [0; 16]
    sys.sockaddr_in([0, 0, 0, 0], port, &mut sa)
    let _ = sys.reuse_addr(&fd)
    var r = sys.bind(&fd, &sa)
    if r.is_ok() {
        r = sys.listen(&fd, if limit == 0 { 1 } else { limit as i32 })
    }
    match r {
        Ok(_) => Ok(TcpListener { fd: fd_into_raw(fd), port: port }),
        Err(e) => {
            let _ = sys.close(fd)
            Err(error_of(e.code))
        }
    }
}

// An established connection nobody has accepted yet, if there is one.
pub fn try_accept(l: &mut TcpListener) -> Option<TcpStream> {
    let f = fd_from_raw(l.fd)
    let r = sys.accept(&f)
    let _ = fd_into_raw(f)
    match r {
        Ok(c) => Some(TcpStream { fd: c }),
        Err(_) => None,
    }
}

// Waits for a connection.
pub async fn accept(l: &mut TcpListener) -> TcpStream {
    loop {
        if let Some(c) = try_accept(l) {
            return c
        }
        let f = fd_from_raw(l.fd)
        let r = await wake.ready(&f, wake.Interest.Read)
        let _ = fd_into_raw(f)
        if r.is_err() {
            return await wait_forever()
        }
    }
}

// A listener the wake source cannot wait on (too many descriptors armed)
// waits for nothing again, as a part's listener with no slot does.
async fn wait_forever() -> TcpStream {
    loop {
        await timer.after(1.s())
    }
}

// Stops listening. Connections not yet accepted are reset by the OS;
// accepted ones go on.
pub fn stop(l: TcpListener) {
    let f = fd_from_raw(l.fd)
    wake.disarm(&f)
    let _ = sys.close(f)
}

// ---- connecting -------------------------------------------------------------

// Opens a connection to addr:port: waits until it is established, or
// says why it is not (Refused, Timeout, NoSlots, NoRoute).
pub async fn connect(addr: u32, port: u16) -> Result<TcpStream, Error> {
    let fd = match sys.tcp_socket() {
        Ok(f) => f,
        Err(e) => return Err(error_of(e.code)),
    }
    var sa: [u8; 16] = [0; 16]
    sys.sockaddr_in(ip_bytes(addr), port, &mut sa)
    match sys.connect(&fd, &sa) {
        Err(e) => {
            if e.code != sys.EINPROGRESS && e.code != sys.EINTR {
                let _ = sys.close(fd)
                return Err(error_of(e.code))
            }
        }
        Ok(_) => return Ok(TcpStream { fd: fd }),
    }
    if (await wake.ready(&fd, wake.Interest.Write)).is_err() {
        let _ = sys.close(fd)
        return Err(Error.NoSlots)
    }
    let err = sys.socket_error(&fd)
    if err == 0 {
        Ok(TcpStream { fd: fd })
    } else {
        let _ = sys.close(fd)
        Err(error_of(err))
    }
}

// ---- streams ----------------------------------------------------------------

// The local port of the connection.
pub fn local_port(s: &TcpStream) -> u16 {
    var sa: [u8; 16] = [0; 16]
    match sys.local_addr(&s.fd, &mut sa) {
        Ok(_) => sys.sockaddr_port(&sa),
        Err(_) => 0,
    }
}

// Nagle's algorithm: the OS's default stays.
pub fn set_nagle(s: &mut TcpStream, on: bool) {}

// Copies what has come into the caller's buffer and gives how much:
// Err(Again) when nothing has, Ok(0) at the end of the peer's data.
pub fn try_read(s: &mut TcpStream, buf: &mut [u8]) -> Result<usize, Error> {
    match sys.read(&s.fd, buf) {
        Ok(n) => Ok(n),
        Err(e) => Err(if e.code == sys.EINTR { Error.Again } else { error_of(e.code) }),
    }
}

// Reads into the caller's buffer: waits until bytes are there, and gives
// how many were copied; Ok(0) is the end of the peer's data.
pub async fn read(s: &mut TcpStream, buf: &mut [u8]) -> Result<usize, Error> {
    loop {
        match try_read(s, buf) {
            Err(Error.Again) => {}
            r => return r,
        }
        if (await wake.ready(&s.fd, wake.Interest.Read)).is_err() {
            return Err(Error.NoSlots)
        }
    }
}

// Copies as much of data as the socket takes and gives how much:
// Err(Again) when it takes nothing now.
pub fn try_write(s: &mut TcpStream, data: &[u8]) -> Result<usize, Error> {
    if data.len() == 0 {
        return Ok(0)
    }
    match sys.send(&s.fd, data) {
        Ok(n) => Ok(n),
        Err(e) => Err(if e.code == sys.EINTR { Error.Again } else if e.code == sys.EPIPE { Error.Closed } else { error_of(e.code) }),
    }
}

// Writes from the caller's buffer: waits for room, copies what fits and
// gives how much (at least one byte of a buffer that has any).
pub async fn write_some(s: &mut TcpStream, data: &[u8]) -> Result<usize, Error> {
    loop {
        match try_write(s, data) {
            Err(Error.Again) => {}
            r => return r,
        }
        if (await wake.ready(&s.fd, wake.Interest.Write)).is_err() {
            return Err(Error.NoSlots)
        }
    }
}

// Writes all of data, waiting for room as often as it takes: std.stream's
// write (docs/http.md §2).
pub async fn write(s: &mut TcpStream, data: &[u8]) -> Result<(), Error> {
    var done: usize = 0
    while done < data.len() {
        done += (await s.write_some(&data[done..]))?
    }
    Ok(())
}

// The same, by its older name.
pub async fn write_all(s: &mut TcpStream, data: &[u8]) -> Result<(), Error> {
    var done: usize = 0
    while done < data.len() {
        done += (await s.write_some(&data[done..]))?
    }
    Ok(())
}

// What was written is the OS's to send once write returns.
pub async fn flush(s: &mut TcpStream) -> Result<(), Error> { Ok(()) }

// Closes this end's direction: a FIN follows what was written.
pub fn shutdown(s: &mut TcpStream) { let _ = sys.shutdown_write(&s.fd) }

// Gives the stream back: the OS sends what was written, then a FIN.
pub fn close(s: TcpStream) {
    let TcpStream { fd } = s
    wake.disarm(&fd)
    let _ = sys.close(fd)
}

// Gives the stream back. The OS closes it as close does (a reset needs
// SO_LINGER, which os.sys does not set).
pub fn abort(s: TcpStream) { close(s) }
