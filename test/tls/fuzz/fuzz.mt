// mote: check --host macos-aarch64
// The record layer under a fuzzer (docs/tls.md §9.4): `fuzz SEED SECS`
// runs, until SECS seconds have passed, rounds of three kinds, each from
// xorshift32 seeded by SEED (test/tls/fuzz.sh gives a new one per run):
//
//  - feed: a server takes a stream of bytes as its client's: a real
//    ClientHello record (the client's own, captured at the start) with
//    bytes flipped, lengths changed and records of random types, lengths
//    and contents after it, cut anywhere;
//  - garbage: the same with no ClientHello, records of random bytes;
//  - noise: a server and a client over std.test.pipe.wire with one byte
//    in RATE flipped on the way, a handshake and data both ways.
//
// Every round must end, with the handshake's Ok or an Error; a trap ends
// the process (fuzz.sh says so, and the seed). The counts are printed.
use exec.full.join
use hal.host
use os.clock
use os.env
use os.stdio
use std.fmt
use std.stream.Error as StreamError
use std.test.pipe.wire
use std.test.pipe.wire.Wire
use tls

const KEY: [u8] = comptime io.read_bytes("../certs/p256.key.der")
const CERT: [u8] = comptime io.read_bytes("../certs/p256.der")

static var X: u32 = 1

fn rnd() -> u32 {
    var x = X
    x = x ^ (x << 13)
    x = x ^ (x >> 17)
    x = x ^ (x << 5)
    X = x
    x
}

fn below(n: u32) -> u32 { if n == 0 { 0 } else { rnd() % n } }

// ---- a stream of bytes from FEED, its writes counted or kept

const FEED_MAX: usize = 40000

static var FEED: [u8; FEED_MAX] = [0; FEED_MAX]
static var FEED_LEN: usize = 0
static var FEED_AT: usize = 0
static var KEPT: [u8; 1024] = [0; 1024]
static var KEPT_LEN: usize = 0

struct Feed {
    keep: bool,
}

async fn read(f: &mut Feed, buf: &mut [u8]) -> Result<usize, StreamError> {
    if FEED_AT == FEED_LEN {
        return Ok(0)
    }
    // a few bytes at a time, as a socket gives them
    var n = 1 + below(600) as usize
    if n > buf.len() {
        n = buf.len()
    }
    if n > FEED_LEN - FEED_AT {
        n = FEED_LEN - FEED_AT
    }
    for i in 0..n {
        buf[i] = FEED[FEED_AT + i]
    }
    FEED_AT += n
    Ok(n)
}

async fn write(f: &mut Feed, data: &[u8]) -> Result<(), StreamError> {
    if f.keep {
        for b in data {
            if KEPT_LEN < 1024 {
                KEPT[KEPT_LEN] = b
                KEPT_LEN += 1
            }
        }
    }
    Ok(())
}

fn close(f: Feed) { let _ = f }

// ---- the rounds

static var COUNT: [u32; 16] = [0; 16]

// The outcome's slot of COUNT: 0 Ok, 1 + the Error's place.
fn slot(r: &Result<(), tls.Error>) -> usize {
    match r {
        Ok(_) => 0,
        Err(tls.Error.Closed) => 1,
        Err(tls.Error.Io) => 2,
        Err(tls.Error.Alert) => 3,
        Err(tls.Error.Protocol) => 4,
        Err(tls.Error.Unsupported) => 5,
        Err(tls.Error.Certificate) => 6,
        Err(tls.Error.Signature) => 7,
        Err(tls.Error.Finished) => 8,
        Err(tls.Error.Busy) => 9,
        Err(tls.Error.TooLarge) => 10,
    }
}

async fn serve_feed(cred: &tls.Credentials) -> Result<(), tls.Error> {
    var s = (await tls.accept(Feed { keep: false }, cred))?
    var buf: [u8; 256] = [0; 256]
    loop {
        match await s.read(&mut buf) {
            Ok(0) => break,
            Ok(_) => {}
            Err(_) => break,
        }
    }
    s.close()
    Ok(())
}

// A record header of type t and length n at FEED[at..], its body random.
fn record(at: usize, t: u8, n: usize) -> usize {
    if at + 5 + n > FEED_MAX {
        return at
    }
    FEED[at] = t
    FEED[at + 1] = 3
    FEED[at + 2] = if below(4) == 0 { below(256) as u8 } else { 3 }
    FEED[at + 3] = (n >> 8) as u8
    FEED[at + 4] = n as u8
    for i in 0..n {
        FEED[at + 5 + i] = rnd() as u8
    }
    at + 5 + n
}

fn make_feed(hello: bool) {
    var at: usize = 0
    if hello {
        for i in 0..KEPT_LEN {
            FEED[i] = KEPT[i]
        }
        at = KEPT_LEN
        // flips, more of them now and then
        let flips = if below(3) == 0 { below(40) } else { below(4) }
        for _ in 0..flips {
            let i = below(at as u32) as usize
            FEED[i] = FEED[i] ^ (1 << (below(8) as u8))
        }
        // a length byte set to anything
        if below(4) == 0 {
            let i = below(9) as usize
            FEED[i] = rnd() as u8
        }
    }
    let records = below(6)
    for _ in 0..records {
        let t = if below(5) == 0 { rnd() as u8 } else { (20 + below(4)) as u8 }
        let n = if below(8) == 0 { below(17000) as usize } else { below(300) as usize }
        at = record(at, t, n)
    }
    // cut anywhere
    if below(3) == 0 && at > 0 {
        at = below(at as u32) as usize
    }
    FEED_LEN = at
    FEED_AT = 0
}

async fn server_side(w: Wire, cred: &tls.Credentials) -> Result<(), tls.Error> {
    var s = (await tls.accept(w, cred))?
    var buf: [u8; 64] = [0; 64]
    let _ = await s.read(&mut buf)
    let _ = await s.write("pong")
    await s.shutdown()
    s.close()
    Ok(())
}

async fn client_side(w: Wire, cfg: &tls.ClientConfig) -> Result<(), tls.Error> {
    var c = (await tls.connect(w, cfg))?
    let _ = await c.write("ping")
    var buf: [u8; 64] = [0; 64]
    loop {
        match await c.read(&mut buf) {
            Ok(0) => break,
            Ok(_) => {}
            Err(_) => break,
        }
    }
    c.close()
    Ok(())
}

async fn noisy(cred: &tls.Credentials, cfg: &tls.ClientConfig, rate: u32, seed: u32) -> (Result<(), tls.Error>, Result<(), tls.Error>) {
    let (w0, w1) = wire.wire()
    wire.noise(rate, seed)
    await join(server_side(w0, cred), client_side(w1, cfg))
}

fn number(i: usize) -> u32 {
    var a: [u8; 16] = [0; 16]
    var v: u32 = 0
    match env.arg(i, &mut a) {
        Some(n) => {
            for k in 0..n {
                v = v *% 10 +% (a[k] -% 0x30) as u32
            }
        }
        None => {}
    }
    v
}

fn main() {
    let seed = number(1)
    let secs = number(2) as u64
    X = if seed == 0 { 1 } else { seed }
    let cred = tls.credentials(&KEY, &CERT).unwrap()
    let cfg = tls.ClientConfig { host: "localhost", anchors: &CERT, verify: true }
    // the client's own ClientHello record, to mutate
    KEPT_LEN = 0
    FEED_LEN = 0
    FEED_AT = 0
    match tls.connect(Feed { keep: true }, &cfg).block() {
        Ok(c) => c.close(),
        Err(_) => {}
    }
    let start = clock.monotonic_ns()
    var rounds: [u32; 3] = [0; 3]
    var b: [u8; 160] = [0; 160]
    while clock.monotonic_ns() - start < secs * 1000000000 {
        let kind = below(3) as usize
        if kind == 2 {
            let (a, c) = noisy(&cred, &cfg, 50 + below(2000), rnd()).block()
            COUNT[slot(&a)] += 1
            COUNT[slot(&c)] += 1
        } else {
            make_feed(kind == 0)
            let r = serve_feed(&cred).block()
            COUNT[slot(&r)] += 1
        }
        rounds[kind] += 1
    }
    let m = fmt.write(&mut b, "fuzz: seed {}, {} s: {} feed, {} garbage, {} noise rounds, no trap\n",
        seed, secs, rounds[0], rounds[1], rounds[2]).unwrap()
    stdio.out(&b[0..m])
    let m2 = fmt.write(&mut b, "outcomes: ok {}, closed {}, io {}, alert {}, protocol {}, unsupported {}, certificate {}, signature {}, finished {}, too large {}\n",
        COUNT[0], COUNT[1], COUNT[2], COUNT[3], COUNT[4], COUNT[5], COUNT[6], COUNT[7], COUNT[8], COUNT[10]).unwrap()
    stdio.out(&b[0..m2])
    host.exit(0)
}
