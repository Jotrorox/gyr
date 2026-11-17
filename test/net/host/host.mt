// mote: check
// std.net on the simulator's network device (docs/sim_net.md §7): the
// address from a DHCP server, a ping answered by the stack, and a TCP echo
// on port 7 to 32 connections at once, each served by a task of its own.
// The other station is test/net/netclient.c, over mote sim --net.
use fmt
use hal.netdev
use hal.{timer, uart}
use net

#[pool(dynamic, stack = clients)]
async fn serve(var s: net.TcpStream) {
    var buf: [u8; 128] = [0; 128]
    loop {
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
            Err(b) => b.s.abort(),
        }
    }
}

async fn main() {
    var log = fmt.logger(uart.tx(GPIO0, baud = 115200))
    let dev = netdev.open()
    net.init(netdev.mac())
    net.dhcp()
    let _ = spawn net.run(dev)
    let _ = spawn server(net.listen(7, 32).unwrap())
    let a = await net.up()
    log.info("address {}.{}.{}.{}", a >> 24, (a >> 16) & 255, (a >> 8) & 255, a & 255)
    loop {
        await timer.after(10.s())
        log.info("{} connections, {} frames dropped by the device", net.in_use() as u32, netdev.dropped())
    }
}
