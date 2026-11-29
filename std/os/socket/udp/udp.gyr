// os.socket.udp: IPv4 UDP sockets (docs/os.md §5). A Udp owns its
// descriptor (affine, closed once), non-blocking: send_to and recv_from
// wait in the executor's wake source (os.wake), and on the spot where no
// executor runs (`.block()`).

use hal.host.{Errno, Fd}
use os.socket
use os.sys
use os.wake

pub affine struct Udp {
    fd: Fd,
}

// A datagram received: its length (what fit in the buffer) and its sender.
pub struct Received {
    pub len: usize,
    pub peer: socket.SocketAddr,
}

// A socket bound to addr (port 0: a free one, which local_addr gives).
pub fn bind(addr: socket.SocketAddr) -> Result<Udp, Errno> {
    let fd = sys.udp_socket()?
    var sa: [u8; 16] = [0; 16]
    sys.sockaddr_in(addr.ip, addr.port, &mut sa)
    match sys.bind(&fd, &sa) {
        Ok(_) => Ok(Udp { fd: fd }),
        Err(e) => {
            let _ = sys.close(fd)
            Err(e)
        }
    }
}

// The address the socket is bound to.
pub fn local_addr(u: &Udp) -> Result<socket.SocketAddr, Errno> {
    var sa: [u8; 16] = [0; 16]
    sys.local_addr(&u.fd, &mut sa)?
    Ok(socket.SocketAddr { ip: sys.sockaddr_ip(&sa), port: sys.sockaddr_port(&sa) })
}

// One datagram of data to to, waiting for room.
pub async fn send_to(u: &mut Udp, data: &[u8], to: socket.SocketAddr) -> Result<(), Errno> {
    var sa: [u8; 16] = [0; 16]
    sys.sockaddr_in(to.ip, to.port, &mut sa)
    loop {
        match sys.send_to(&u.fd, data, &sa) {
            Err(e) => {
                if e.code != sys.EAGAIN && e.code != sys.EINTR {
                    return Err(e)
                }
            }
            Ok(_) => return Ok(()),
        }
        await wake.ready(&u.fd, wake.Interest.Write)?
    }
}

// The next datagram into buf (cut to it), waiting for one.
pub async fn recv_from(u: &mut Udp, buf: &mut [u8]) -> Result<Received, Errno> {
    var sa: [u8; 16] = [0; 16]
    loop {
        match sys.recv_from(&u.fd, buf, &mut sa) {
            Err(e) => {
                if e.code != sys.EAGAIN && e.code != sys.EINTR {
                    return Err(e)
                }
            }
            Ok(n) => return Ok(Received { len: n, peer: socket.SocketAddr { ip: sys.sockaddr_ip(&sa), port: sys.sockaddr_port(&sa) } }),
        }
        await wake.ready(&u.fd, wake.Interest.Read)?
    }
}

// Closes the socket. Its closer.
pub fn close(u: Udp) {
    let Udp { fd } = u
    wake.disarm(&fd)
    let _ = sys.close(fd)
}
