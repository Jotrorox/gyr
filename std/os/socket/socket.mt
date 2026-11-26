// os.socket: IPv4 TCP listeners (docs/os.md §5); the connections are
// os.socket.tcp's TcpStream. A TcpListener owns its descriptor (affine,
// closed once); its descriptor is non-blocking, and accept waits for a
// connection in the executor's wake source (os.wake): an idle server is
// asleep.

use exec.event
use hal.host
use hal.host.{Errno, Fd}
use os.socket.tcp
use os.sys
use os.wake

// An IPv4 address and port.
pub struct SocketAddr {
    pub ip: [u8; 4],
    pub port: u16,
}

// 127.0.0.1:port. Port 0 asks the OS for a free one (local_addr says
// which).
pub fn localhost(port: u16) -> SocketAddr { SocketAddr { ip: [127, 0, 0, 1], port: port } }

// 0.0.0.0:port: every address of the machine.
pub fn any(port: u16) -> SocketAddr { SocketAddr { ip: [0, 0, 0, 0], port: port } }

pub affine struct TcpListener {
    fd: Fd,
}

// The backlog of connections not yet accepted: as many as the kernel
// allows (Linux caps it at net.core.somaxconn, 4096 by default; macOS at
// kern.ipc.somaxconn, 128), so a burst of connections waits for accept
// rather than having its SYNs dropped.
pub const BACKLOG: i32 = 4096

// A listener bound to addr (with SO_REUSEADDR, so a server restarts at
// once on its port).
pub fn listen(addr: SocketAddr) -> Result<TcpListener, Errno> {
    let fd = sys.tcp_socket()?
    var sa: [u8; 16] = [0; 16]
    sys.sockaddr_in(addr.ip, addr.port, &mut sa)
    let r = bind_listen(&fd, &sa)
    match r {
        Ok(_) => Ok(TcpListener { fd: fd }),
        Err(e) => {
            let _ = sys.close(fd)
            Err(e)
        }
    }
}

fn bind_listen(fd: &Fd, sa: &[u8; 16]) -> Result<(), Errno> {
    sys.reuse_addr(fd)?
    sys.bind(fd, sa)?
    sys.listen(fd, BACKLOG)
}

// The address the listener is bound to (its port, when listen asked for 0).
pub fn local_addr(l: &TcpListener) -> Result<SocketAddr, Errno> {
    var sa: [u8; 16] = [0; 16]
    sys.local_addr(&l.fd, &mut sa)?
    Ok(SocketAddr { ip: sys.sockaddr_ip(&sa), port: sys.sockaddr_port(&sa) })
}

// The next connection: one already waiting is taken at once (a server
// accepts a burst of them in one turn), else the wait is in the wake
// source: on io_uring one submitted accept, elsewhere readiness and the
// call again.
pub async fn accept(l: &mut TcpListener) -> Result<tcp.TcpStream, Errno> {
    loop {
        match sys.accept(&l.fd) {
            Err(e) => {
                if e.code != sys.EAGAIN && e.code != sys.EINTR {
                    return Err(e)
                }
            }
            Ok(c) => return Ok(tcp.of_fd(c)),
        }
        if host.wake_ring() {
            if event.executor() {
                match await wake.accept(&l.fd) {
                    Err(e) => {
                        if e.code != sys.EAGAIN && e.code != sys.EINTR {
                            return Err(e)
                        }
                    }
                    Ok(c) => return Ok(tcp.of_fd(c)),
                }
                continue
            }
        }
        await wake.ready(&l.fd, wake.Interest.Read)?
    }
}

// Closes the listener. Its closer.
pub fn close(l: TcpListener) {
    let TcpListener { fd } = l
    wake.disarm(&fd)
    let _ = sys.close(fd)
}
