// mote: check --host macos-aarch64
// A TCP echo over loopback within one program on the host's executor
// (docs/os.md §8, docs/exec.md §16): the server task listens on a free
// port of 127.0.0.1, hands the port over in a Signal, accepts and echoes
// until the client closes its side; main connects, writes, shuts down and
// reads everything back. Every wait (accept, connect, read, write) is in
// the wake source: kqueue. run.sh runs it natively on macOS against
// echo.macos-aarch64.expected (os.socket is task 74's on Linux).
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
    (await s.write("ping over loopback, through kqueue")).unwrap()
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
