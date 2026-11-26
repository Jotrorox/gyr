// mote: check
// os.socket and os.socket.tcp (docs/os.md §5) under .block(), where no
// executor runs: every wait is on the spot (os.wake's wait_fd). A
// listener on a free port of 127.0.0.1, a connection to it, bytes each
// way, a shutdown read as the end; a connection refused. The executor's
// echo is test/os/echo.mt. Run by ../../run.sh through `mote test`.
use os.socket
use os.socket.tcp
use os.sys
use std.str

#[test]
fn bytes_each_way_over_loopback() {
    var l = socket.listen(socket.localhost(0)).unwrap()
    let port = socket.local_addr(&l).unwrap().port
    assert(port != 0)
    var c = tcp.connect(socket.localhost(port)).block().unwrap()
    var s = socket.accept(&mut l).block().unwrap()
    c.write("ping").block().unwrap()
    var b: [u8; 16] = [0; 16]
    let n = s.read(&mut b).block().unwrap()
    assert(str.eq(&b[0..n], "ping"))
    s.write("pong").block().unwrap()
    let m = c.read(&mut b).block().unwrap()
    assert(str.eq(&b[0..m], "pong"))
    tcp.shutdown(&c).unwrap()
    assert(s.read(&mut b).block().unwrap() == 0)
    tcp.close(s)
    tcp.close(c)
    socket.close(l)
}

#[test]
fn a_connection_refused() {
    // a port just let go of: nothing listens there
    let l = socket.listen(socket.localhost(0)).unwrap()
    let port = socket.local_addr(&l).unwrap().port
    socket.close(l)
    match tcp.connect(socket.localhost(port)).block() {
        Ok(c) => {
            tcp.close(c)
            assert(false)
        }
        Err(e) => assert(e.code == sys.ECONNREFUSED),
    }
}
