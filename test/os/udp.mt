// mote: check --host macos-aarch64
// UDP over loopback on the executor (docs/os.md §5): a server task binds
// a free port of 127.0.0.1 and hands it over in a Signal, then answers
// each datagram with its bytes reversed until one says "bye"; main sends
// three and reads each answer, its sender the server's port. Every
// receive waits in the wake source. run.sh runs it on both AArch64 hosts.
use exec.full.Signal
use os.socket
use os.socket.udp
use os.stdio
use std.fmt

static PORT: Signal<u16> = Signal.new()

async fn server() {
    var u = udp.bind(socket.localhost(0)).unwrap()
    PORT.signal(udp.local_addr(&u).unwrap().port)
    var b: [u8; 32] = [0; 32]
    loop {
        let r = (await udp.recv_from(&mut u, &mut b)).unwrap()
        var out: [u8; 32] = [0; 32]
        var i: usize = 0
        while i < r.len {
            out[i] = b[r.len - 1 - i]
            i += 1
        }
        (await udp.send_to(&mut u, &out[0..r.len], r.peer)).unwrap()
        if r.len == 3 && b[0] == 98 {
            break
        }
    }
    udp.close(u)
}

async fn main() {
    spawn server()
    let port = await PORT.wait()
    var u = udp.bind(socket.localhost(0)).unwrap()
    let to = socket.localhost(port)
    var b: [u8; 32] = [0; 32]
    var line: [u8; 64] = [0; 64]
    let msgs: [[u8; 5]; 2] = ["hello", "mote!"]
    for m in msgs {
        (await udp.send_to(&mut u, &m, to)).unwrap()
        let r = (await udp.recv_from(&mut u, &mut b)).unwrap()
        let n = fmt.write(&mut line, "{} -> {} (from the server's port: {})\n", &m, &b[0..r.len], r.peer.port == port).unwrap()
        stdio.out(&line[0..n])
    }
    (await udp.send_to(&mut u, "bye", to)).unwrap()
    let r = (await udp.recv_from(&mut u, &mut b)).unwrap()
    let n = fmt.write(&mut line, "bye -> {}\n", &b[0..r.len]).unwrap()
    stdio.out(&line[0..n])
    udp.close(u)
}
