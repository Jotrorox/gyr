// mote: size
// A TCP echo server on port 7 (RFC 862): what a connection sends, it gets
// back. The stack's task owns the device; a task accepts connections and
// spawns one of four serve tasks for each; a connection beyond those is
// reset.
//
// The device here is std.test.loopback, which hands back every frame it
// is sent, so the program is whole without a board: main is the server's
// own client. It connects to the host's address, sends two lines, logs
// what comes back and closes. On a part with a network device, that
// device is what net.run is given, and main ends after the spawns.
use fmt
use hal.{timer, uart}
use net
use std.test.loopback

#[pool(4)]
async fn serve(var s: net.TcpStream) {
    var buf: [u8; 128] = [0; 128]
    loop {
        // into the task's buffer, and back out of it
        let n = match await s.read(&mut buf) {
            Ok(n) => n,
            Err(_) => 0,
        }
        if n == 0 {
            break
        }
        if (await s.write_all(&buf[0..n])).is_err() {
            break
        }
    }
    s.close()
}

async fn server(listener: net.TcpListener) {
    var l = listener
    loop {
        let s = await l.accept()
        match spawn serve(s) {
            Ok(_) => {}
            Err(b) => b.s.abort(),   // four are being served already
        }
    }
}

async fn main() {
    var log = fmt.logger(uart.tx(GPIO0, baud = 115200))
    net.init([0x02, 0, 0, 0, 0, 0x01])
    net.set_addr(net.ip(10, 0, 0, 2), net.ip(255, 255, 255, 0), 0)
    let _ = spawn net.run(loopback.loopback<4096>())
    // listening before any task runs, so no SYN finds the port closed
    let _ = spawn server(net.listen(7, 4).unwrap())

    var buf: [u8; 32] = [0; 32]
    match await net.connect(net.addr(), 7) {
        Ok(conn) => {
            var c = conn
            log.info("connected from port {}", c.local_port())
            let _ = await c.write_all("hello, ")
            let _ = await c.write_all("echo\n")
            var got: usize = 0
            while got < 12 {
                match await c.read(&mut buf[got..]) {
                    Ok(n) => {
                        if n == 0 { break }
                        got += n
                    }
                    Err(_) => break,
                }
            }
            log.info("echoed {} bytes, the last {}", got as u32, buf[got - 1])
            c.close()
        }
        Err(_) => log.info("no connection"),
    }
    // the close runs its course: FIN, ACK both ways, TIME-WAIT
    await timer.after(100.ms())
    log.info("{} connections left", net.in_use() as u32)
    await timer.after(11.s())
    log.info("{} connections left", net.in_use() as u32)
    loop {
        await timer.after(1.s())
    }
}
