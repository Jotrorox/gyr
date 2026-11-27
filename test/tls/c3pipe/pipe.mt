// mote: check --std ../../../std
// std.tls's server and client against each other on the simulated
// ESP32-C3 (docs/tls.md §9.3, §11): test/tls/pipe's P-256 handshake, data
// both ways and close_notify, on the RV32 backend; test/tls/run.sh runs it
// (a minute of wall time) and prints its cycles.
use exec.full.join
use std.str
use std.test.pipe.wire
use std.test.pipe.wire.Wire
use tls

const P256_KEY: [u8] = comptime io.read_bytes("../certs/p256.key.der")
const P256_CERT: [u8] = comptime io.read_bytes("../certs/p256.der")
const ED_KEY: [u8] = comptime io.read_bytes("../certs/ed25519.key.der")
const ED_CERT: [u8] = comptime io.read_bytes("../certs/ed25519.der")
const LEAF_KEY: [u8] = comptime io.read_bytes("../certs/leaf.key.der")
const LEAF_CERT: [u8] = comptime io.read_bytes("../certs/leaf.der")
const CA_CERT: [u8] = comptime io.read_bytes("../certs/ca.der")

// The server: the handshake, then a line in and its answer out, then
// close_notify. What it read, its length.
async fn server(w: Wire, cred: &tls.Credentials, got: &mut [u8; 64]) -> Result<usize, tls.Error> {
    var s = (await tls.accept(w, cred))?
    var n: usize = 0
    match await s.read(&mut got[0..64]) {
        Ok(k) => { n = k }
        Err(_) => {
            s.close()
            return Err(tls.Error.Io)
        }
    }
    let _ = await s.write("pong")
    await s.shutdown()
    s.close()
    Ok(n)
}

async fn client(w: Wire, cfg: &tls.ClientConfig, got: &mut [u8; 64]) -> Result<usize, tls.Error> {
    var c = (await tls.connect(w, cfg))?
    let _ = await c.write("ping")
    var n: usize = 0
    loop {
        match await c.read(&mut got[n..64]) {
            Ok(0) => break,
            Ok(k) => { n += k }
            Err(_) => {
                c.close()
                return Err(tls.Error.Io)
            }
        }
    }
    c.close()
    Ok(n)
}

async fn both(cred: &tls.Credentials, cfg: &tls.ClientConfig, a: &mut [u8; 64], b: &mut [u8; 64]) -> (Result<usize, tls.Error>, Result<usize, tls.Error>) {
    let (w0, w1) = wire.wire()
    await join(server(w0, cred, a), client(w1, cfg, b))
}

fn exchange(cred: &tls.Credentials, cfg: &tls.ClientConfig) -> bool {
    var a: [u8; 64] = [0; 64]
    var b: [u8; 64] = [0; 64]
    match both(cred, cfg, &mut a, &mut b).block() {
        (Ok(n), Ok(m)) => n == 4 && m == 4 && str.eq(&a[0..4], "ping") && str.eq(&b[0..4], "pong"),
        _ => false,
    }
}

#[test]
fn p256_self_signed() {
    let cred = tls.credentials(&P256_KEY, &P256_CERT).unwrap()
    let cfg = tls.ClientConfig { host: "mote.local", anchors: &P256_CERT, verify: true }
    assert(exchange(&cred, &cfg))
}
