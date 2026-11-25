// os.socket.tcp: an IPv4 TCP connection (docs/os.md §5), a std.stream
// Stream (read, write, close), so std.http's server and client run over
// it. Its descriptor is affine and non-blocking: a read or write that
// would block waits in the executor's wake source (os.wake), and where no
// executor runs (`.block()`) on the spot.

use hal.host.{Errno, Fd}
use os.socket
use os.sys
use os.wake
use std.stream

pub affine struct TcpStream {
    fd: Fd,
}

// A connection of a descriptor the program owns (accept's).
pub fn of_fd(fd: Fd) -> TcpStream { TcpStream { fd: fd } }

// A connection to addr, waiting until it is made or refused.
pub async fn connect(addr: socket.SocketAddr) -> Result<TcpStream, Errno> {
    let fd = sys.tcp_socket()?
    var sa: [u8; 16] = [0; 16]
    sys.sockaddr_in(addr.ip, addr.port, &mut sa)
    match sys.connect(&fd, &sa) {
        Err(e) => {
            if e.code != sys.EINPROGRESS && e.code != sys.EINTR {
                let _ = sys.close(fd)
                return Err(e)
            }
        }
        Ok(_) => return Ok(TcpStream { fd: fd }),
    }
    match await wake.ready(&fd, wake.Interest.Write) {
        Ok(_) => {}
        Err(e) => {
            let _ = sys.close(fd)
            return Err(e)
        }
    }
    // writable: made, or refused (SO_ERROR says which)
    let err = sys.socket_error(&fd)
    if err == 0 {
        Ok(TcpStream { fd: fd })
    } else {
        let _ = sys.close(fd)
        Err(Errno { code: err })
    }
}

fn error_of(e: Errno) -> stream.Error {
    if e.code == sys.ETIMEDOUT { stream.Error.Timeout } else { stream.Error.Reset }
}

// Reads at most buf.len() bytes, waiting for at least one: Ok(0) once the
// peer has closed its side and everything it sent was read.
pub async fn read(s: &mut TcpStream, buf: &mut [u8]) -> Result<usize, stream.Error> {
    loop {
        match sys.read(&s.fd, buf) {
            Err(e) => {
                if e.code != sys.EAGAIN && e.code != sys.EINTR {
                    return Err(error_of(e))
                }
            }
            Ok(n) => return Ok(n),
        }
        match await wake.ready(&s.fd, wake.Interest.Read) {
            Ok(_) => {}
            Err(e) => return Err(error_of(e)),
        }
    }
}

// Writes all of data, waiting for room as often as it takes.
pub async fn write(s: &mut TcpStream, data: &[u8]) -> Result<(), stream.Error> {
    var at: usize = 0
    while at < data.len() {
        match sys.write(&s.fd, &data[at..data.len()]) {
            Ok(n) => { at += n }
            Err(e) => {
                if e.code != sys.EAGAIN && e.code != sys.EINTR {
                    return Err(error_of(e))
                }
                match await wake.ready(&s.fd, wake.Interest.Write) {
                    Ok(_) => {}
                    Err(x) => return Err(error_of(x)),
                }
            }
        }
    }
    Ok(())
}

// No more writes: the peer reads its end (Ok(0)) once it has the rest.
pub fn shutdown(s: &TcpStream) -> Result<(), Errno> { sys.shutdown_write(&s.fd) }

// Closes the connection. Its closer, and std.stream's close.
pub fn close(s: TcpStream) {
    let TcpStream { fd } = s
    wake.disarm(&fd)
    let _ = sys.close(fd)
}
