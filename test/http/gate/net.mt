// mote: size --tasks --std ../../../std
// The web-server gate's server alone on the simulated ESP32-C3, on the
// simulator's network device (docs/wifi.md §9, docs/sim_net.md §8): the
// board's program with hal.netdev in place of the Wi-Fi driver. The
// address comes by DHCP from the host station (test/net/netclient.c -H,
// which then opens 64 connections and fetches both paths on each); the
// serve lines are web.mt's (test/hw/esp32c3/http.sh checks), the page the
// same file, the SHT40 the script's mock.
use exec.full.{with_timeout, Watch}
use fmt
use hal.netdev
use hal.{i2c, timer, uart}
use net
use sht40
use std.http
use std.http.{Get, Invalid}

const PAGE: [u8] = comptime io.read_bytes("index.html")

struct Sample {
    seq: u16,
    temp: q<8, 8>,
}

static latest: Watch<Sample> = Watch.new()

// ---- serve: the same lines in web/web.mt and test/http/gate/net.mt (http.sh checks)
#[pool(dynamic, stack = conns)]
async fn serve(var conn: net.TcpStream) {
    var buf: [u8; ..384] = []
    while let Ok(req) = await with_timeout(10.s(), http.read_request(&mut conn, &mut buf)) {
        match (req.method, req.path) {
            (Get, "/") => await http.respond(&mut conn, 200, "text/html", &PAGE),
            (Get, "/temp") => await http.respond_fmt(&mut conn, 200, "application/json",
                "{{\"seq\": {}, \"c\": {}}}", latest.get().seq, latest.get().temp),
            (Invalid, _) => await http.refuse(&mut conn, req.error),
            _ => await http.respond(&mut conn, 404, "text/plain", "not found"),
        }
        if !req.keep_alive {
            break
        }
    }
    conn.close()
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

async fn sensor() -> never {
    var bus = i2c.i2c(GPIO5, GPIO6)
    var s = sht40.new(&mut bus)
    var seq: u16 = 0
    loop {
        if let Ok(t) = await s.read_celsius() {
            seq +%= 1
            latest.set(Sample { seq: seq, temp: t })
        }
        await timer.after(1.s())
    }
}

async fn main() {
    var log = fmt.logger(uart.tx(GPIO0, baud = 115200))
    let dev = netdev.open()
    net.init(netdev.mac())
    net.dhcp()
    let _ = spawn net.run(dev)
    let _ = spawn server(net.listen(80, 64).unwrap())
    let _ = spawn sensor()
    let a = await net.up()
    log.info("up {}.{}.{}.{}", a >> 24, (a >> 16) & 255, (a >> 8) & 255, a & 255)
    fmt.close(log).leak()
}
