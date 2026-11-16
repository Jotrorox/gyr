// mote: check
// 4000 bytes through an echo server and back over a loopback device that
// loses every seventh frame it is sent: SYNs, data, ACKs and FINs alike.
// The stack's task, its timers and the handles' waits run on the full
// executor; what arrives must be what was sent, in order, whatever was
// lost on the way, and both ends must close. test/net/run.sh runs it and
// locks the log.
use exec.full.with_timeout
use fmt
use hal.{timer, uart}
use net
use std.test.loopback

const TOTAL: u32 = 4000

// Byte i of the stream.
fn byte_at(i: u32) -> u8 { ((i *% 31 +% (i >> 8)) % 251) as u8 }

async fn server(var l: net.TcpListener) {
    var buf: [u8; 100] = [0; 100]
    loop {
        var s = await l.accept()
        loop {
            let n = match await s.read(&mut buf) {
                Ok(n) => n,
                Err(_) => 0,
            }
            if n == 0 { break }
            if (await s.write_all(&buf[0..n])).is_err() { break }
        }
        s.close()
    }
}

async fn main() {
    var log = fmt.logger(uart.tx(GPIO0, baud = 115200))
    net.init([0x02, 0, 0, 0, 0, 0x01])
    net.set_addr(net.ip(10, 0, 0, 2), net.ip(255, 255, 255, 0), 0)
    let _ = spawn net.run(loopback.lossy<4096>(7))
    let _ = spawn server(net.listen(7, 2).unwrap())
    // main is the client: it writes the stream in pieces of 70 bytes and
    // reads the echo as it comes
    match await net.connect(net.addr(), 7) {
        Ok(c) => {
            var s = c
            var buf: [u8; 64] = [0; 64]
            var got: u32 = 0
            var bad: u32 = 0
            var at: u32 = 0
            var piece: [u8; 70] = [0; 70]
            // write a piece, read back what has come, until all is back
            while got < TOTAL {
                if at < TOTAL && s.writable() >= 70 {
                    var n: u32 = 0
                    while n < 70 && at + n < TOTAL {
                        piece[n as usize] = byte_at(at + n)
                        n += 1
                    }
                    let _ = await s.write_all(&piece[0..n as usize])
                    at += n
                }
                match await with_timeout(20.ms(), s.read(&mut buf)) {
                    Ok(r) => {
                        let n = r.unwrap_or(0)
                        var k: usize = 0
                        while k < n {
                            if buf[k] != byte_at(got) { bad += 1 }
                            got += 1
                            k += 1
                        }
                    }
                    Err(_) => {}
                }
            }
            log.info("echoed {} bytes, {} wrong", got, bad)
            s.shutdown()
            // the server closes when it has read the end
            let end = await s.read(&mut buf)
            log.info("end of stream {}", end == Ok(0))
            s.close()
        }
        Err(_) => log.info("no connection"),
    }
    await timer.after(15.s())
    log.info("{} connections left", net.in_use() as u32)
    loop {
        await timer.after(1.s())
    }
}
