// mote: check --host linux-aarch64
// hal.linux.tty over a pseudo-terminal pair (docs/hal_linux.md §6), as
// hal.traits' UartTx and UartRx: the slave opened as a port in raw mode at
// 115200 baud, bytes written through UartTx read on the master, and the
// master's bytes read through UartRx, a carriage return among them (raw
// mode: no CR-to-NL translation, no echo). run.sh runs it in a container
// (no kernel module needed), built for io_uring and for epoll. Then
// hal.linux.spi's Dev as a hal.traits.SpiBus: no kernel module simulates
// an spidev, so the container has none, and open's error is all a run
// shows (layout.mt checks the requests and the transfer's layout).
use exec.full
use fmt.sink
use hal.linux.spi
use hal.linux.tty
use hal.traits.{SpiBus, UartRx, UartTx}
use os.stdio

async fn exchange<S: SpiBus>(s: &mut S) -> bool {
    let tx: [u8; 2] = [0x9F, 0]
    var rx: [u8; 2] = [0; 2]
    (await s.transfer(&tx, &mut rx)).is_ok()
}

async fn send<T: UartTx>(t: &mut T, s: &[u8]) {
    for b in s {
        await t.write(b)
    }
}

async fn recv<R: UartRx>(r: &mut R, buf: &mut [u8]) {
    var i: usize = 0
    while i < buf.len() {
        buf[i] = await r.read()
        i += 1
    }
}

async fn main() {
    var out = stdio.stdout()
    var m = match tty.pty() {
        Ok(m) => m,
        Err(e) => {
            let _ = sink.print(&mut out, "ptmx: errno {}\n", e.code)
            return
        }
    }
    var name: [u8; 32] = [0; 32]
    let n = match tty.pty_name(&m, &mut name) {
        Ok(n) => n,
        Err(_) => 0,
    }
    var u = match tty.open(&name[0..n], 115200) {
        Ok(u) => u,
        Err(e) => {
            let _ = sink.print(&mut out, "open: errno {}\n", e.code)
            tty.close(m)
            return
        }
    }
    stdio.out("slave opened raw at 115200\n")
    await send(&mut u, "hello")
    var got: [u8; 16] = [0; 16]
    var have: usize = 0
    while have < 5 {
        match await tty.read_some(&mut m, &mut got[have..16]) {
            Ok(k) => {
                if k == 0 { break }
                have += k
            }
            Err(_) => break,
        }
    }
    stdio.out("master read: ")
    stdio.out(&got[0..have])
    stdio.out("\n")
    let _ = await tty.write_all(&mut m, "ping\r")
    var four: [u8; 5] = [0; 5]
    await recv(&mut u, &mut four)
    stdio.out("port read: ")
    stdio.out(&four[0..4])
    let _ = sink.print(&mut out, ", then byte {}\n", four[4])
    tty.close(u)
    tty.close(m)
    match spi.open("/dev/spidev0.0", spi.MODE_0, 1_000_000) {
        Ok(d) => {
            var dev = d
            let _ = sink.print(&mut out, "spidev0.0: transfer {}\n", await exchange(&mut dev))
            spi.close(dev)
        }
        Err(e) => { let _ = sink.print(&mut out, "spidev0.0: errno {}\n", e.code) }
    }
}
