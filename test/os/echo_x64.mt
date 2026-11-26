// mote: size --host linux-x86_64
// test/os/echo.mt for linux-x86_64 (docs/x64.md §6.1): async fn main on
// the full executor, its wake source io_uring (mote size's last line).
// run.sh runs it there natively, or with --wake epoll in
// MOTE_CONTAINER_AMD64.
use exec.full.Signal
use os.socket
use os.socket.tcp
use os.stdio
use std.fmt

static PORT: Signal<u16> = Signal.new()

async fn server() {
    var l = socket.listen(socket.localhost(0)).unwrap()
    PORT.signal(socket.local_addr(&l).unwrap().port)
    var c = (await socket.accept(&mut l)).unwrap()
    var b: [u8; 8] = [0; 8]   // small: the echo takes several reads
    var total: usize = 0
    loop {
        let n = (await c.read(&mut b)).unwrap()
        if n == 0 { break }
        total += n
        (await c.write(&b[0..n])).unwrap()
    }
    tcp.close(c)
    socket.close(l)
    var line: [u8; 64] = [0; 64]
    let m = fmt.write(&mut line, "server: echoed {} bytes, then the end\n", total).unwrap()
    stdio.out(&line[0..m])
}

async fn main() {
    spawn server()
    let port = await PORT.wait()
    var s = (await tcp.connect(socket.localhost(port))).unwrap()
    (await s.write("ping over loopback, through the wake source")).unwrap()
    tcp.shutdown(&s).unwrap()
    var b: [u8; 64] = [0; 64]
    var at: usize = 0
    loop {
        let n = (await s.read(&mut b[at..64])).unwrap()
        if n == 0 { break }
        at += n
    }
    tcp.close(s)
    var line: [u8; 96] = [0; 96]
    let m = fmt.write(&mut line, "client: {} bytes back: {}\n", at, &b[0..at]).unwrap()
    stdio.out(&line[0..m])
}
