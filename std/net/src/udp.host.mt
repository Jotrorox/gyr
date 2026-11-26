// std.net's UDP sockets on a host (docs/net.md §14): udp.mt's names and
// types over std.os's sockets. A Udp is not affine, as on a part: a socket
// is opened for the program's life; unbind() gives the port back, and the
// handle, and any copy of it, must not be used after.

use hal.host.{fd_from_raw, fd_into_raw}
use os.sys
use os.wake

pub struct Udp {
    fd: i32,
    port: u16,
}

// Where a datagram came from, and the bytes of it copied out.
pub struct From {
    pub addr: u32,
    pub port: u16,
    pub len: usize,
}

// A socket on `port`, on every address of the machine; 0 lets the OS pick
// a free one (port() says which).
pub fn udp(port: u16) -> Result<Udp, Error> {
    let fd = match sys.udp_socket() {
        Ok(f) => f,
        Err(e) => return Err(error_of(e.code)),
    }
    var sa: [u8; 16] = [0; 16]
    sys.sockaddr_in([0, 0, 0, 0], port, &mut sa)
    match sys.bind(&fd, &sa) {
        Ok(_) => {}
        Err(e) => {
            let _ = sys.close(fd)
            return Err(error_of(e.code))
        }
    }
    var got: [u8; 16] = [0; 16]
    let _ = sys.local_addr(&fd, &mut got)
    Ok(Udp { fd: fd_into_raw(fd), port: sys.sockaddr_port(&got) })
}

// The socket's port.
pub fn port(u: &Udp) -> u16 { u.port }

// Gives the port back.
pub fn unbind(u: Udp) {
    let f = fd_from_raw(u.fd)
    wake.disarm(&f)
    let _ = sys.close(f)
}

// Hands a datagram of data to the OS for addr:port, or says why not:
// Again when the socket's buffer is full.
pub fn try_send_to(u: &mut Udp, addr: u32, port: u16, data: &[u8]) -> Result<(), Error> {
    var sa: [u8; 16] = [0; 16]
    sys.sockaddr_in(ip_bytes(addr), port, &mut sa)
    let f = fd_from_raw(u.fd)
    let r = sys.send_to(&f, data, &sa)
    let _ = fd_into_raw(f)
    match r {
        Ok(_) => Ok(()),
        Err(e) => Err(if e.code == sys.EINTR { Error.Again } else { error_of(e.code) }),
    }
}

// Sends a datagram, waiting while the socket's buffer is full.
pub async fn send_to(u: &mut Udp, addr: u32, port: u16, data: &[u8]) -> Result<(), Error> {
    loop {
        match try_send_to(u, addr, port, data) {
            Err(Error.Again) => {}
            r => return r,
        }
        let f = fd_from_raw(u.fd)
        let w = await wake.ready(&f, wake.Interest.Write)
        let _ = fd_into_raw(f)
        if w.is_err() {
            return Err(Error.NoSlots)
        }
    }
}

// The next datagram queued for the socket, its bytes copied into buf (cut
// to it): Err(Again) when none is.
pub fn try_recv_from(u: &mut Udp, buf: &mut [u8]) -> Result<From, Error> {
    var sa: [u8; 16] = [0; 16]
    let f = fd_from_raw(u.fd)
    let r = sys.recv_from(&f, buf, &mut sa)
    let _ = fd_into_raw(f)
    match r {
        Ok(n) => Ok(From { addr: ip_word(sys.sockaddr_ip(&sa)), port: sys.sockaddr_port(&sa), len: n }),
        Err(e) => Err(if e.code == sys.EINTR { Error.Again } else { error_of(e.code) }),
    }
}

// Waits for a datagram.
pub async fn recv_from(u: &mut Udp, buf: &mut [u8]) -> Result<From, Error> {
    loop {
        match try_recv_from(u, buf) {
            Err(Error.Again) => {}
            r => return r,
        }
        let f = fd_from_raw(u.fd)
        let w = await wake.ready(&f, wake.Interest.Read)
        let _ = fd_into_raw(f)
        if w.is_err() {
            return Err(Error.NoSlots)
        }
    }
}
