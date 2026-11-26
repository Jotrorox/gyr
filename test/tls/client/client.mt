// mote: check --host macos-aarch64
// std.tls's client against another TLS 1.3 server (docs/tls.md §10):
// `client PORT KEY` connects to 127.0.0.1:PORT, trusts test/tls/certs'
// KEY certificate (p256, ed25519, or ca for the CA's chain) and names the
// host it was made for, asks for / and prints the first line of what
// comes back and how many bytes did, until the server closes.
// test/tls/run.sh runs it against `openssl s_server -www`.
use hal.host
use net
use os.env
use os.stdio
use std.fmt
use std.str
use tls

const P256: [u8] = comptime io.read_bytes("../certs/p256.der")
const ED25519: [u8] = comptime io.read_bytes("../certs/ed25519.der")
const CA: [u8] = comptime io.read_bytes("../certs/ca.der")

async fn main() {
    var a: [u8; 16] = [0; 16]
    var port: u16 = 0
    let n = env.arg(1, &mut a).unwrap()
    for i in 0..n {
        port = port * 10 + (a[i] - 0x30) as u16
    }
    let k = env.arg(2, &mut a).unwrap()
    let cfg = if str.eq(&a[0..k], "ed25519") {
        tls.ClientConfig { host: "mote.local", anchors: &ED25519, verify: true }
    } else if str.eq(&a[0..k], "ca") {
        tls.ClientConfig { host: "mote.local", anchors: &CA, verify: true }
    } else {
        tls.ClientConfig { host: "localhost", anchors: &P256, verify: true }
    }
    let s = match await net.connect(net.ip(127, 0, 0, 1), port) {
        Ok(s) => s,
        Err(_) => {
            stdio.out("connect failed\n")
            host.exit(1)
        }
    }
    var c = match await tls.connect(s, &cfg) {
        Ok(c) => c,
        Err(e) => {
            var b: [u8; 64] = [0; 64]
            let why: &flash [u8] = match e {
                tls.Error.Closed => "Closed",
                tls.Error.Io => "Io",
                tls.Error.Alert => "Alert",
                tls.Error.Protocol => "Protocol",
                tls.Error.Unsupported => "Unsupported",
                tls.Error.Certificate => "Certificate",
                tls.Error.Signature => "Signature",
                tls.Error.Finished => "Finished",
                tls.Error.Busy => "Busy",
                tls.Error.TooLarge => "TooLarge",
            }
            let m = fmt.write(&mut b, "handshake failed: {}\n", why).unwrap()
            stdio.out(&b[0..m])
            host.exit(1)
        }
    }
    if (await c.write("GET / HTTP/1.0\r\n\r\n")).is_err() {
        stdio.out("write failed\n")
        c.close()
        host.exit(1)
    }
    var buf: [u8; 4096] = [0; 4096]
    var got: usize = 0
    var total: usize = 0
    var status: u8 = 0
    loop {
        match await c.read(&mut buf[got..4096]) {
            Ok(0) => break,
            Ok(m) => {
                total += m
                got = if got + m > 2048 { 2048 } else { got + m }
            }
            Err(_) => {
                status = 2
                break
            }
        }
    }
    c.close()
    var line: usize = 0
    while line < got && buf[line] != 0x0d && buf[line] != 0x0a {
        line += 1
    }
    stdio.out(&buf[0..line])
    var b: [u8; 64] = [0; 64]
    let m = fmt.write(&mut b, "\nread {} bytes, {}\n", total, if status == 0 { "then close_notify" } else { "then the stream failed" }).unwrap()
    stdio.out(&b[0..m])
    host.exit(status as i32)
}
