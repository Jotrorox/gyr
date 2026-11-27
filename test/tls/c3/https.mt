// mote: check --std ../../../std
// The web-server gate with tls on the ESP32-C3 (docs/tls.md §7, §10):
// test/http/gate/net.mt's server on the simulator's network device, its
// connections wrapped by tls.accept under test/tls/certs/p256.cred
// (loaded with from_bytes into a static at the start), on port 443.
// test/tls/run.sh reads the tls line of its `mote size`: std.tls's RAM per
// connection on the C3, against the plan's 24 KB.
use exec.full.{with_timeout, Watch}
use fmt
use hal.netdev
use hal.uart
use net
use std.bytes
use std.http
use std.http.{Get, Invalid}
use tls

const PAGE: [u8] = comptime io.read_bytes("../../http/gate/index.html")
const CRED_FILE: [u8] = comptime io.read_bytes("../certs/p256.cred")

struct Sample {
    seq: u16,
    temp: q<8, 8>,
}

static latest: Watch<Sample> = Watch.new()

// the credentials, from the file at the start
static var CRED: tls.Credentials = tls.Credentials { key: tls.Key { kind: 0, secret: [0; 32], public: [0; 65] }, chain: [] }

// ---- serve: test/http/gate/net.mt's lines, the stream a TLS connection
#[pool(dynamic, stack = conns)]
async fn serve(conn: net.TcpStream) {
    var s = match await tls.accept(conn, &CRED) {
        Ok(s) => s,
        Err(_) => return,
    }
    var buf: [u8; ..384] = []
    while let Ok(req) = await with_timeout(10.s(), http.read_request(&mut s, &mut buf)) {
        match (req.method, req.path) {
            (Get, "/") => await http.respond(&mut s, 200, "text/html", &PAGE),
            (Get, "/temp") => await http.respond_fmt(&mut s, 200, "application/json",
                "{{\"seq\": {}, \"c\": {}}}", latest.get().seq, latest.get().temp),
            (Invalid, _) => await http.refuse(&mut s, req.error),
            _ => await http.respond(&mut s, 404, "text/plain", "not found"),
        }
        if !req.keep_alive {
            break
        }
    }
    await s.shutdown()
    s.close()
}

async fn server(listener: net.TcpListener) -> never {
    var l = listener
    loop {
        let s = await l.accept()
        match spawn serve(s) {
            Ok(_) => {}
            Err(b) => b.conn.abort(),
        }
    }
}
// ---- end serve

async fn main() {
    var log = fmt.logger(uart.tx(GPIO0, baud = 115200))
    CRED = bytes.from_bytes<tls.Credentials>(&CRED_FILE).unwrap()
    latest.set(Sample { seq: 1, temp: 21.5 })
    let dev = netdev.open()
    net.init(netdev.mac())
    net.dhcp()
    let _ = spawn net.run(dev)
    let _ = spawn server(net.listen(443, 4).unwrap())
    let a = await net.up()
    log.info("up {}.{}.{}.{}", a >> 24, (a >> 16) & 255, (a >> 8) & 255, a & 255)
    fmt.close(log).leak()
}
