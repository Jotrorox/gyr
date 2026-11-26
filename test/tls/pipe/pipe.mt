// mote: check --host macos-aarch64
// std.tls's two ends against each other over std.test.pipe's wire
// (docs/tls.md §9.3), natively: the handshake with a P-256 and with an
// Ed25519 server key, a CA's chain, data both ways, close_notify; and
// the client's refusals: a chain no anchor vouches for, a host the
// certificate does not name.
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

#[test]
fn ed25519_self_signed() {
    let cred = tls.credentials(&ED_KEY, &ED_CERT).unwrap()
    let cfg = tls.ClientConfig { host: "mote.local", anchors: &ED_CERT, verify: true }
    assert(exchange(&cred, &cfg))
}

// The CA's leaf alone, and the leaf with the CA after it: the client
// trusts the CA.
#[test]
fn chain_to_a_ca() {
    let cfg = tls.ClientConfig { host: "mote.local", anchors: &CA_CERT, verify: true }
    let leaf = tls.credentials(&LEAF_KEY, &LEAF_CERT).unwrap()
    assert(exchange(&leaf, &cfg))
    var chain: [u8; 1024] = [0; 1024]
    var n: usize = 0
    for b in LEAF_CERT {
        chain[n] = b
        n += 1
    }
    for b in CA_CERT {
        chain[n] = b
        n += 1
    }
    let both = tls.credentials(&LEAF_KEY, &chain[0..n]).unwrap()
    assert(exchange(&both, &cfg))
}

fn refused(cred: &tls.Credentials, cfg: &tls.ClientConfig) -> bool {
    var a: [u8; 64] = [0; 64]
    var b: [u8; 64] = [0; 64]
    match both(cred, cfg, &mut a, &mut b).block() {
        (Err(tls.Error.Alert), Err(tls.Error.Certificate)) => true,
        _ => false,
    }
}

// A chain no anchor vouches for, and a name the certificate does not
// have: the client sends bad_certificate, the server hears it.
#[test]
fn refusals() {
    let cred = tls.credentials(&P256_KEY, &P256_CERT).unwrap()
    let stranger = tls.ClientConfig { host: "mote.local", anchors: &CA_CERT, verify: true }
    assert(refused(&cred, &stranger))
    let elsewhere = tls.ClientConfig { host: "example.org", anchors: &P256_CERT, verify: true }
    assert(refused(&cred, &elsewhere))
    // not checking the chain, the client goes on
    let trusting = tls.ClientConfig { host: "example.org", anchors: &CA_CERT, verify: false }
    assert(exchange(&cred, &trusting))
}
