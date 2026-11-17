// mote: size --std ../../../../std
// The Phase 3 web-server gate (docs/wifi.md §8): doc.pdf's web server on
// the ESP32-C3. main joins the network with one call, wifi.join, starts
// std.net on the Wi-Fi driver's frames, gets an address by DHCP and
// serves port 80: 64 connections, / the page from flash, /temp the SHT40
// (I2C0, SDA GPIO5, SCL GPIO6) as JSON, keep-alive, and a connection given
// up after ten seconds without a request. The log (the address, and why
// the join failed) is on the USB-Serial-JTAG console, which
// test/hw/esp32c3/http.sh reads with `mote flash --monitor`.
//
// The size table is the gate's numbers: the Mote code, the stack's RAM,
// the blob and its heap, each on its line (docs/wifi.md §8).
use exec.full.{with_timeout, Watch}
use fmt
use hal.{i2c, timer, usbjtag}
use hal.arch.riscv.esp_wifi as wifi
use net
use sht40
use std.http
use std.http.{Get, Invalid}

const PAGE: [u8] = comptime io.read_bytes("index.html")
const SSID: [u8] = comptime io.read_bytes("wifi/ssid")
const PSK: [u8] = comptime io.read_bytes("wifi/psk")

struct Sample {
    seq: u16,
    temp: q<8, 8>,
}

static latest: Watch<Sample> = Watch.new()

// ---- serve: the same lines in web/web.mt and test/http/gate/loop.mt (http.sh checks)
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
    var log = fmt.logger(usbjtag.tx())
    match await wifi.join(&SSID, &PSK) {
        Ok(dev) => {
            net.init(wifi.mac())
            let _ = spawn net.run(dev)
            net.dhcp()
            let a = await net.up()
            log.info("up {}.{}.{}.{}", (a >> 24) as u8, (a >> 16) as u8, (a >> 8) as u8, a as u8)
            let _ = spawn server(net.listen(80, 64).unwrap())
            let _ = spawn sensor()
        }
        Err(_) => log.warn("wifi: not joined, reason {}", wifi.reason()),
    }
    fmt.close(log).leak()
}
