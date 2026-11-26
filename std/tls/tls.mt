// std.tls: TLS 1.3 (RFC 8446) over a std.stream.Stream, as server and as
// client (docs/tls.md). One cipher suite, TLS_CHACHA20_POLY1305_SHA256;
// X25519 for the key exchange; Ed25519 and ECDSA P-256 with SHA-256 for
// the server's signature; no session resumption, no 0-RTT, no client
// certificates of its own. Behind a feature: a project names it in
// mote.toml, `[std] features = { net = ["tls"] }`, and without that the
// `use` is an error, so a build without it has none of it.
//
//     let cred = bytes.from_bytes<tls.Credentials>(&CRED).unwrap()
//     async fn serve(conn: net.TcpStream) {
//         var s = match await tls.accept(conn, &cred) { Ok(s) => s, Err(_) => return }
//         ... http.read_request(&mut s, &mut buf) ...    // a Conn is a Stream
//         await s.shutdown()
//         s.close()
//     }
//
// A connection's buffers and keys are in tls.mem, CONNECTIONS of them; a
// Conn holds its stream and the number of its slot, and gives the slot
// back when it is closed (it is affine: a cancelled task's glue closes
// it).
use std.stream.Error as StreamError
use std.stream.Stream
use tls.mem
use tls.mem.{RX, TX_PLAIN}

// Tier 2: the full executor waits for the stream, and a record is 16 KB.
pub const REQUIRES: Str = "datastacks"
// The feature a project names to use it (src/modreq.c).
pub const FEATURE: Str = "net.tls"

// Why a handshake failed or a connection ended.
pub enum Error {
    Closed,          // the peer closed the stream
    Io,              // the stream failed
    Alert,           // the peer sent a fatal alert (Conn's alert() says which)
    Protocol,        // the peer broke the protocol: an alert was sent
    Unsupported,     // the peer offers nothing this end has (cipher suite, group, signature)
    Certificate,     // the server's chain is not vouched for, or does not name the host
    Signature,       // CertificateVerify does not verify
    Finished,        // a Finished does not match: the peers do not share the keys
    Busy,            // every slot of tls.mem is taken
    TooLarge,        // a handshake message longer than the receive buffer
}

// A server's private key: KEY_ED25519 (the seed in secret, the public key
// in public[0..32]) or KEY_P256 (the scalar, big endian; the uncompressed
// point). A wire struct: a file of these bytes is loaded with from_bytes.
pub struct Key wire {
    pub kind: u8,
    pub secret: [u8; 32],
    pub public: [u8; 65],
}

pub const KEY_ED25519: u8 = 1
pub const KEY_P256: u8 = 2

// A server's credentials: its key and its certificate chain, the DER
// certificates one after another, its own first (docs/tls.md §3).
pub const CHAIN_MAX: usize = 4096

pub struct Credentials wire {
    pub key: Key,
    pub chain: [u8; ..CHAIN_MAX],
}

// What a client checks of the server.
pub struct ClientConfig {
    pub host: &flash [u8],  // the server's name: sent (server_name) and looked for in its certificate; empty: neither
    pub anchors: &flash [u8], // the certificates trusted, DER one after another
    pub verify: bool,      // false: the chain is not checked (the signature over the handshake still is)
}

// A TLS connection over the stream T.
pub affine struct Conn<T> {
    io: T,
    slot: usize,
}

// content types (§5.1), handshake types (§4), alerts (§6)
const CT_CCS: u8 = 20
const CT_ALERT: u8 = 21
const CT_HS: u8 = 22
const CT_APP: u8 = 23
const HT_CLIENT_HELLO: u8 = 1
const HT_SERVER_HELLO: u8 = 2
const HT_NEW_SESSION_TICKET: u8 = 4
const HT_ENCRYPTED_EXTENSIONS: u8 = 8
const HT_CERTIFICATE: u8 = 11
const HT_CERTIFICATE_REQUEST: u8 = 13
const HT_CERTIFICATE_VERIFY: u8 = 15
const HT_FINISHED: u8 = 20
const HT_KEY_UPDATE: u8 = 24
const A_CLOSE_NOTIFY: u8 = 0
const A_UNEXPECTED_MESSAGE: u8 = 10
const A_BAD_RECORD_MAC: u8 = 20
const A_RECORD_OVERFLOW: u8 = 22
const A_HANDSHAKE_FAILURE: u8 = 40
const A_BAD_CERTIFICATE: u8 = 42
const A_ILLEGAL_PARAMETER: u8 = 47
const A_DECODE_ERROR: u8 = 50
const A_DECRYPT_ERROR: u8 = 51
const A_PROTOCOL_VERSION: u8 = 70
const A_INTERNAL_ERROR: u8 = 80
const A_MISSING_EXTENSION: u8 = 109

// the one cipher suite, group and signature schemes
const SUITE: u16 = 0x1303
const GROUP_X25519: u16 = 0x001d
const SIG_P256: u16 = 0x0403
const SIG_ED25519: u16 = 0x0807

// What a HelloRetryRequest has for its random (§4.1.3).
const HRR_RANDOM: [u8; 32] = [
    0xcf, 0x21, 0xad, 0x74, 0xe5, 0x9a, 0x61, 0x11, 0xbe, 0x1d, 0x8c, 0x02, 0x1e, 0x65, 0xb8, 0x91,
    0xc2, 0xa2, 0x11, 0x16, 0x7a, 0xbb, 0x8c, 0x5e, 0x07, 0x9e, 0x09, 0xe2, 0xc8, 0xa8, 0x33, 0x9c,
]

// CertificateVerify's content before the transcript hash (§4.4.3): 64
// spaces, the context string and a zero.
const CV_SERVER: [u8] = "                                                                TLS 1.3, server CertificateVerify\0"

// ---- slots ------------------------------------------------------------------------

fn claim() -> Option<usize> {
    for i in 0..mem.CONNECTIONS {
        if !mem.STATE[i].used {
            let s = &mut mem.STATE[i]
            s.used = true
            s.rd.on = false
            s.rd.seq = 0
            s.wr.on = false
            s.wr.seq = 0
            s.transcript = th_new()
            s.ctype = 0
            s.at = 0
            s.end = 0
            s.fill = 0
            s.wtype = 0
            s.eof = false
            s.broken = false
            s.alert = 0
            return Some(i)
        }
    }
    None
}

// Gives the slot back, its keys wiped.
fn release(slot: usize) {
    let s = &mut mem.STATE[slot]
    s.rd.secret = [0; 32]
    s.rd.key = [0; 32]
    s.wr.secret = [0; 32]
    s.wr.key = [0; 32]
    s.used = false
}

// ---- reading records ---------------------------------------------------------------

// Reads exactly rx[a..b] from the stream.
async fn read_exact<T: Stream>(io: &mut T, slot: usize, a: usize, b: usize) -> Result<(), Error> {
    var at = a
    while at < b {
        match await io.read(&mut mem.RXBUF[slot][at..b]) {
            Ok(0) => return Err(Error.Closed),
            Ok(n) => { at += n }
            Err(_) => return Err(Error.Io),
        }
    }
    Ok(())
}

// Reads the next record into rx[base..] and opens it: its content type
// and the length of its plaintext, at rx[base + 5..]. A ChangeCipherSpec
// (§5, middlebox compatibility) comes back as CT_CCS, never opened.
async fn next_record<T: Stream>(io: &mut T, slot: usize, base: usize) -> Result<(u8, usize), Error> {
    (await read_exact(io, slot, base, base + 5))?
    let rx = &mem.RXBUF[slot]
    let ctype = rx[base]
    let len = (rx[base + 3] as usize) << 8 | rx[base + 4] as usize
    if ctype < CT_CCS || ctype > CT_APP || rx[base + 1] != 3 {
        return Err(Error.Protocol)
    }
    if len > 16384 + 256 || base + 5 + len > RX {
        return Err(if base > 0 { Error.TooLarge } else { Error.Protocol })
    }
    (await read_exact(io, slot, base + 5, base + 5 + len))?
    let st = &mut mem.STATE[slot]
    if ctype == CT_CCS {
        if len != 1 || mem.RXBUF[slot][base + 5] != 1 {
            return Err(Error.Protocol)
        }
        return Ok((CT_CCS, 1))
    }
    if !st.rd.on {
        if ctype == CT_APP || len > 16384 {
            return Err(Error.Protocol)
        }
        return Ok((ctype, len))
    }
    if ctype != CT_APP {
        // after the keys, everything but a CCS is protected (§5.2); an
        // alert in the clear may still come from a peer that failed early
        if ctype == CT_ALERT && len == 2 {
            return Ok((CT_ALERT, 2))
        }
        return Err(Error.Protocol)
    }
    match open(&mut st.rd, &mut mem.RXBUF[slot][base..base + 5 + len], len) {
        Some((n, inner)) => {
            if n > 16384 {
                return Err(Error.Protocol)
            }
            Ok((inner, n))
        }
        None => Err(Error.Protocol),
    }
}

// The next handshake message, whole, at rx[start..start + 4 + len]: its
// type, start and body length. It may come after others in the record
// already read, or span records: the part read is moved to the front of
// rx and the next record read after it. The transcript is not touched.
async fn next_message<T: Stream>(io: &mut T, slot: usize) -> Result<(u8, usize, usize), Error> {
    loop {
        let st = &mut mem.STATE[slot]
        let avail = st.end - st.at
        if st.ctype == CT_HS && avail >= 4 {
            let rx = &mem.RXBUF[slot]
            let a = st.at
            let len = (rx[a + 1] as usize) << 16 | (rx[a + 2] as usize) << 8 | rx[a + 3] as usize
            if len > RX - 512 {
                return Err(Error.TooLarge)
            }
            if avail >= 4 + len {
                st.at = a + 4 + len
                return Ok((rx[a], a, len))
            }
        }
        var keep: usize = 0
        if st.ctype == CT_HS && avail > 0 {
            let a = st.at
            for i in 0..avail {
                mem.RXBUF[slot][i] = mem.RXBUF[slot][a + i]
            }
            keep = avail
        }
        st.at = 0
        st.end = keep
        let (ctype, n) = (await next_record(io, slot, keep))?
        let st = &mut mem.STATE[slot]
        if ctype == CT_CCS {
            continue
        }
        if ctype == CT_ALERT {
            st.alert = mem.RXBUF[slot][keep + 6]
            return Err(Error.Alert)
        }
        if ctype != CT_HS || n == 0 {
            return Err(Error.Protocol)
        }
        for i in 0..n {
            mem.RXBUF[slot][keep + i] = mem.RXBUF[slot][keep + 5 + i]
        }
        st.ctype = CT_HS
        st.end = keep + n
    }
}

// ---- writing records ----------------------------------------------------------------

// Sends what tx holds as one record: protected once the write keys are
// set, else in the clear with `version` in its header.
async fn flush<T: Stream>(io: &mut T, slot: usize, version: u8) -> Result<(), Error> {
    let st = &mut mem.STATE[slot]
    let n = st.fill
    if n == 0 {
        return Ok(())
    }
    var len: usize = 0
    if st.wr.on {
        len = seal(&mut st.wr, &mut mem.TXBUF[slot], n, st.wtype)
    } else {
        let tx = &mut mem.TXBUF[slot]
        tx[0] = st.wtype
        tx[1] = 3
        tx[2] = version
        tx[3] = (n >> 8) as u8
        tx[4] = n as u8
        len = 5 + n
    }
    st.fill = 0
    match await io.write(&mem.TXBUF[slot][0..len]) {
        Ok(_) => Ok(()),
        Err(_) => Err(Error.Io),
    }
}

// Appends data of content type ctype to the record being made, sending
// each full one.
async fn put<T: Stream>(io: &mut T, slot: usize, ctype: u8, data: &[u8]) -> Result<(), Error> {
    if mem.STATE[slot].fill > 0 && mem.STATE[slot].wtype != ctype {
        (await flush(io, slot, 3))?
    }
    mem.STATE[slot].wtype = ctype
    var i: usize = 0
    while i < data.len() {
        let st = &mut mem.STATE[slot]
        var k = data.len() - i
        if k > TX_PLAIN - st.fill {
            k = TX_PLAIN - st.fill
        }
        let at = 5 + st.fill
        for j in 0..k {
            mem.TXBUF[slot][at + j] = data[i + j]
        }
        st.fill += k
        i += k
        if st.fill == TX_PLAIN {
            (await flush(io, slot, 3))?
        }
    }
    Ok(())
}

// A handshake message: into the transcript and out.
async fn put_hs<T: Stream>(io: &mut T, slot: usize, msg: &[u8]) -> Result<(), Error> {
    th_update(&mut mem.STATE[slot].transcript, msg)
    await put(io, slot, CT_HS, msg)
}

// Sends a fatal alert (best effort) and gives `e` back.
async fn fail<T: Stream>(io: &mut T, slot: usize, desc: u8, e: Error) -> Error {
    mem.STATE[slot].fill = 0
    let a: [u8; 2] = [2, desc]
    if (await put(io, slot, CT_ALERT, &a)).is_ok() {
        let _ = await flush(io, slot, 3)
    }
    mem.STATE[slot].alert = desc
    mem.STATE[slot].broken = true
    e
}

// The message the transcript takes, rx[start..start + 4 + len].
fn hear(slot: usize, start: usize, len: usize) {
    th_update(&mut mem.STATE[slot].transcript, &mem.RXBUF[slot][start..start + 4 + len])
}

// A middlebox-compatibility ChangeCipherSpec (§D.4), in the clear.
async fn send_ccs<T: Stream>(io: &mut T) -> Result<(), Error> {
    let ccs: [u8; 6] = [CT_CCS, 3, 3, 0, 1, 1]
    match await io.write(&ccs) {
        Ok(_) => Ok(()),
        Err(_) => Err(Error.Io),
    }
}

// ---- building and reading messages ------------------------------------------------

fn w8(b: &mut [u8], n: &mut usize, v: usize) {
    b[n] = v as u8
    n = n + 1
}

fn w16(b: &mut [u8], n: &mut usize, v: usize) {
    w8(b, n, v >> 8)
    w8(b, n, v)
}

fn w24(b: &mut [u8], n: &mut usize, v: usize) {
    w8(b, n, v >> 16)
    w16(b, n, v)
}

fn wb(b: &mut [u8], n: &mut usize, data: &[u8]) {
    for i in 0..data.len() {
        b[n + i] = data[i]
    }
    n = n + data.len()
}

// A cursor over a message body: reads past `end` set `bad` and give 0.
struct Rd {
    pos: usize,
    end: usize,
    bad: bool,
}

fn r8(d: &[u8], r: &mut Rd) -> usize {
    if r.pos + 1 > r.end {
        r.bad = true
        return 0
    }
    r.pos += 1
    d[r.pos - 1] as usize
}

fn r16(d: &[u8], r: &mut Rd) -> usize {
    let hi = r8(d, r)
    hi << 8 | r8(d, r)
}

fn r24(d: &[u8], r: &mut Rd) -> usize {
    let hi = r8(d, r)
    hi << 16 | r16(d, r)
}

// Skips n bytes; where they started.
fn rskip(r: &mut Rd, n: usize) -> usize {
    let at = r.pos
    if n > r.end - r.pos {
        r.bad = true
        r.pos = r.end
        return at
    }
    r.pos += n
    at
}

// What a server takes from a ClientHello.
struct Hello {
    sid: [u8; 32],
    sid_len: usize,
    suite: bool,       // TLS_CHACHA20_POLY1305_SHA256 offered
    version: bool,     // supported_versions has TLS 1.3
    share: bool,       // a key share of X25519, in key
    key: [u8; 32],
    sig_p256: bool,    // signature_algorithms has ecdsa_secp256r1_sha256
    sig_ed25519: bool, //                       ed25519
    comp: bool,        // compression methods are the null one
}

fn parse_client_hello(d: &[u8], start: usize, len: usize) -> Option<Hello> {
    var h = Hello { sid: [0; 32], sid_len: 0, suite: false, version: false, share: false, key: [0; 32], sig_p256: false, sig_ed25519: false, comp: false }
    var r = Rd { pos: start, end: start + len, bad: false }
    let _ = r16(d, &mut r)            // legacy_version
    let _ = rskip(&mut r, 32)         // random
    let sl = r8(d, &mut r)
    if sl > 32 {
        return None
    }
    let sa = rskip(&mut r, sl)
    if r.bad {
        return None
    }
    for i in 0..sl {
        h.sid[i] = d[sa + i]
    }
    h.sid_len = sl
    let cl = r16(d, &mut r)
    let ca = rskip(&mut r, cl)
    if r.bad || cl % 2 != 0 {
        return None
    }
    var i: usize = 0
    while i < cl {
        if (d[ca + i] as u16) << 8 | d[ca + i + 1] as u16 == SUITE {
            h.suite = true
        }
        i += 2
    }
    let ml = r8(d, &mut r)
    let ma = rskip(&mut r, ml)
    h.comp = !r.bad && ml == 1 && d[ma] == 0
    let el = r16(d, &mut r)
    if r.bad || el != r.end - r.pos {
        return None
    }
    while r.pos < r.end {
        let typ = r16(d, &mut r)
        let xl = r16(d, &mut r)
        let xa = rskip(&mut r, xl)
        if r.bad {
            return None
        }
        var x = Rd { pos: xa, end: xa + xl, bad: false }
        if typ == 0x002b {
            // supported_versions: a list of versions
            let n = r8(d, &mut x)
            let a = rskip(&mut x, n)
            var k: usize = 0
            while !x.bad && k + 1 < n {
                if d[a + k] == 3 && d[a + k + 1] == 4 {
                    h.version = true
                }
                k += 2
            }
        } else if typ == 0x0033 {
            // key_share: KeyShareEntry list
            let n = r16(d, &mut x)
            let e = x.pos + n
            if n != xl - 2 {
                return None
            }
            while !x.bad && x.pos < e {
                let g = r16(d, &mut x)
                let kl = r16(d, &mut x)
                let ka = rskip(&mut x, kl)
                if !x.bad && g == GROUP_X25519 as usize && kl == 32 && !h.share {
                    for k in 0..32 {
                        h.key[k] = d[ka + k]
                    }
                    h.share = true
                }
            }
        } else if typ == 0x000d {
            // signature_algorithms
            let n = r16(d, &mut x)
            let a = rskip(&mut x, n)
            var k: usize = 0
            while !x.bad && k + 1 < n {
                let s = (d[a + k] as u16) << 8 | d[a + k + 1] as u16
                if s == SIG_P256 {
                    h.sig_p256 = true
                }
                if s == SIG_ED25519 {
                    h.sig_ed25519 = true
                }
                k += 2
            }
        }
        if x.bad {
            return None
        }
    }
    if r.bad {
        return None
    }
    Some(h)
}

// What a client takes from a ServerHello: the server's X25519 key; None
// when it is not one this client can go on with.
fn parse_server_hello(d: &[u8], start: usize, len: usize, sid: &[u8; 32]) -> Result<[u8; 32], u8> {
    var r = Rd { pos: start, end: start + len, bad: false }
    let _ = r16(d, &mut r)
    let ra = rskip(&mut r, 32)
    if r.bad {
        return Err(A_DECODE_ERROR)
    }
    var hrr = true
    for i in 0..32 {
        if d[ra + i] != HRR_RANDOM[i] {
            hrr = false
        }
    }
    if hrr {
        return Err(A_HANDSHAKE_FAILURE)   // it asks for a group or cookie this client does not do
    }
    let sl = r8(d, &mut r)
    let sa = rskip(&mut r, sl)
    if r.bad || sl != 32 {
        return Err(A_ILLEGAL_PARAMETER)
    }
    for i in 0..32 {
        if d[sa + i] != sid[i] {
            return Err(A_ILLEGAL_PARAMETER)
        }
    }
    let suite = r16(d, &mut r)
    let comp = r8(d, &mut r)
    let el = r16(d, &mut r)
    if r.bad || el != r.end - r.pos {
        return Err(A_DECODE_ERROR)
    }
    if suite != SUITE as usize || comp != 0 {
        return Err(A_ILLEGAL_PARAMETER)
    }
    var version = false
    var key: [u8; 32] = [0; 32]
    var share = false
    while r.pos < r.end {
        let typ = r16(d, &mut r)
        let xl = r16(d, &mut r)
        let xa = rskip(&mut r, xl)
        if r.bad {
            return Err(A_DECODE_ERROR)
        }
        if typ == 0x002b && xl == 2 && d[xa] == 3 && d[xa + 1] == 4 {
            version = true
        } else if typ == 0x0033 && xl == 36 {
            let g = (d[xa] as usize) << 8 | d[xa + 1] as usize
            let kl = (d[xa + 2] as usize) << 8 | d[xa + 3] as usize
            if g != GROUP_X25519 as usize || kl != 32 {
                return Err(A_ILLEGAL_PARAMETER)
            }
            for k in 0..32 {
                key[k] = d[xa + 4 + k]
            }
            share = true
        }
    }
    if !version {
        return Err(A_PROTOCOL_VERSION)
    }
    if !share {
        return Err(A_MISSING_EXTENSION)
    }
    Ok(key)
}

// CertificateVerify's content for a transcript hash (§4.4.3).
fn cv_content(th: &[u8; 32]) -> [u8; 130] {
    var c: [u8; 130] = [0; 130]
    for i in 0..98 {
        c[i] = CV_SERVER[i]
    }
    for i in 0..32 {
        c[98 + i] = th[i]
    }
    c
}

// ---- the server ---------------------------------------------------------------------

// A TLS server's handshake on io (§2): the connection, or why not. The
// stream is closed when it fails.
pub async fn accept<T: Stream>(io: T, cred: &Credentials) -> Result<Conn<T>, Error> {
    let slot = match claim() {
        Some(s) => s,
        None => {
            io.close()
            return Err(Error.Busy)
        }
    }
    var c: Conn<T> = Conn { io: io, slot: slot }
    match await server_handshake(&mut c.io, slot, cred) {
        Ok(_) => Ok(c),
        Err(e) => {
            c.close()
            Err(e)
        }
    }
}

async fn server_handshake<T: Stream>(io: &mut T, slot: usize, cred: &Credentials) -> Result<(), Error> {
    // ClientHello
    let (typ, start, len) = (await next_message(io, slot))?
    if typ != HT_CLIENT_HELLO {
        return Err(await fail(io, slot, A_UNEXPECTED_MESSAGE, Error.Protocol))
    }
    let h = match parse_client_hello(&mem.RXBUF[slot], start + 4, len) {
        Some(h) => h,
        None => return Err(await fail(io, slot, A_DECODE_ERROR, Error.Protocol)),
    }
    if !h.version {
        return Err(await fail(io, slot, A_PROTOCOL_VERSION, Error.Unsupported))
    }
    let p256 = cred.key.kind == KEY_P256
    if !h.suite || !h.share || (p256 && !h.sig_p256) || (!p256 && !h.sig_ed25519) {
        return Err(await fail(io, slot, A_HANDSHAKE_FAILURE, Error.Unsupported))
    }
    if !h.comp {
        return Err(await fail(io, slot, A_ILLEGAL_PARAMETER, Error.Protocol))
    }
    hear(slot, start, len)
    if mem.STATE[slot].at != mem.STATE[slot].end {
        return Err(await fail(io, slot, A_UNEXPECTED_MESSAGE, Error.Protocol))
    }
    // ServerHello
    var rnd: [u8; 64] = [0; 64]
    await random(&mut rnd)
    var eph: [u8; 32] = [0; 32]
    for i in 0..32 {
        eph[i] = rnd[32 + i]
    }
    let ecdhe = x25519(&eph, &h.key)
    if x25519_is_zero(&ecdhe) {
        return Err(await fail(io, slot, A_ILLEGAL_PARAMETER, Error.Protocol))
    }
    let public = x25519_base(&eph)
    var m: [u8; 160] = [0; 160]
    var n: usize = 0
    w8(&mut m, &mut n, HT_SERVER_HELLO as usize)
    w24(&mut m, &mut n, 0)
    w16(&mut m, &mut n, 0x0303)
    wb(&mut m, &mut n, &rnd[0..32])
    w8(&mut m, &mut n, h.sid_len)
    wb(&mut m, &mut n, &h.sid[0..h.sid_len])
    w16(&mut m, &mut n, SUITE as usize)
    w8(&mut m, &mut n, 0)
    w16(&mut m, &mut n, 6 + 40)
    w16(&mut m, &mut n, 0x002b)
    w16(&mut m, &mut n, 2)
    w16(&mut m, &mut n, 0x0304)
    w16(&mut m, &mut n, 0x0033)
    w16(&mut m, &mut n, 36)
    w16(&mut m, &mut n, GROUP_X25519 as usize)
    w16(&mut m, &mut n, 32)
    wb(&mut m, &mut n, &public)
    var z: usize = 1
    w24(&mut m, &mut z, n - 4)
    (await put_hs(io, slot, &m[0..n]))?
    (await flush(io, slot, 3))?
    if h.sid_len > 0 {
        (await send_ccs(io))?
    }
    // the handshake keys
    let hs = handshake_secret(&ecdhe)
    let th1 = th_digest(&mem.STATE[slot].transcript)
    let c_hs = derive_secret(&hs, "c hs traffic", &th1)
    let s_hs = derive_secret(&hs, "s hs traffic", &th1)
    set_keys(&mut mem.STATE[slot].wr, &s_hs)
    set_keys(&mut mem.STATE[slot].rd, &c_hs)
    // EncryptedExtensions, empty
    let ee: [u8; 6] = [HT_ENCRYPTED_EXTENSIONS, 0, 0, 2, 0, 0]
    (await put_hs(io, slot, &ee))?
    // Certificate: no context, each certificate with no extensions
    let chain = &cred.chain[0..cred.chain.len()]
    var total: usize = 0
    var at: usize = 0
    while at < chain.len() {
        match der_read(chain, at) {
            Some(t) => {
                total += 3 + (t.end - at) + 2
                at = t.end
            }
            None => return Err(await fail(io, slot, A_INTERNAL_ERROR, Error.Protocol)),
        }
    }
    n = 0
    w8(&mut m, &mut n, HT_CERTIFICATE as usize)
    w24(&mut m, &mut n, 4 + total)
    w8(&mut m, &mut n, 0)
    w24(&mut m, &mut n, total)
    (await put_hs(io, slot, &m[0..n]))?
    at = 0
    while at < chain.len() {
        let t = match der_read(chain, at) {
            Some(t) => t,
            None => return Err(Error.Protocol),
        }
        n = 0
        w24(&mut m, &mut n, t.end - at)
        (await put_hs(io, slot, &m[0..n]))?
        (await put_hs(io, slot, &chain[at..t.end]))?
        let none: [u8; 2] = [0, 0]
        (await put_hs(io, slot, &none))?
        at = t.end
    }
    // CertificateVerify
    let content = cv_content(&th_digest(&mem.STATE[slot].transcript))
    n = 0
    w8(&mut m, &mut n, HT_CERTIFICATE_VERIFY as usize)
    w24(&mut m, &mut n, 0)
    if p256 {
        let rs = match p256_sign(&cred.key.secret, &sha256_of(&content)) {
            Some(rs) => rs,
            None => return Err(await fail(io, slot, A_INTERNAL_ERROR, Error.Protocol)),
        }
        var der: [u8; 72] = [0; 72]
        let dl = p256_sig_der(&rs, &mut der)
        w16(&mut m, &mut n, SIG_P256 as usize)
        w16(&mut m, &mut n, dl)
        wb(&mut m, &mut n, &der[0..dl])
    } else {
        let sig = ed25519_sign(&cred.key.secret, &content)
        w16(&mut m, &mut n, SIG_ED25519 as usize)
        w16(&mut m, &mut n, 64)
        wb(&mut m, &mut n, &sig)
    }
    z = 1
    w24(&mut m, &mut z, n - 4)
    (await put_hs(io, slot, &m[0..n]))?
    // Finished
    let vd = finished_data(&s_hs, &th_digest(&mem.STATE[slot].transcript))
    n = 0
    w8(&mut m, &mut n, HT_FINISHED as usize)
    w24(&mut m, &mut n, 32)
    wb(&mut m, &mut n, &vd)
    (await put_hs(io, slot, &m[0..n]))?
    (await flush(io, slot, 3))?
    // the application keys; the client's Finished is over this transcript
    let ms = master_secret(&hs)
    let th2 = th_digest(&mem.STATE[slot].transcript)
    let c_ap = derive_secret(&ms, "c ap traffic", &th2)
    let s_ap = derive_secret(&ms, "s ap traffic", &th2)
    set_keys(&mut mem.STATE[slot].wr, &s_ap)
    let (typ2, start2, len2) = match await next_message(io, slot) {
        Ok(x) => x,
        Err(Error.Protocol) => return Err(await fail(io, slot, A_BAD_RECORD_MAC, Error.Protocol)),
        Err(e) => return Err(e),
    }
    if typ2 != HT_FINISHED || len2 != 32 {
        return Err(await fail(io, slot, A_UNEXPECTED_MESSAGE, Error.Protocol))
    }
    let want = finished_data(&c_hs, &th2)
    if !ct_eq(&want, &mem.RXBUF[slot][start2 + 4..start2 + 36]) {
        return Err(await fail(io, slot, A_DECRYPT_ERROR, Error.Finished))
    }
    if mem.STATE[slot].at != mem.STATE[slot].end {
        return Err(await fail(io, slot, A_UNEXPECTED_MESSAGE, Error.Protocol))
    }
    set_keys(&mut mem.STATE[slot].rd, &c_ap)
    mem.STATE[slot].ctype = 0
    Ok(())
}

// ---- the client ---------------------------------------------------------------------

// A TLS client's handshake on io (§2): the connection, or why not. The
// stream is closed when it fails.
pub async fn connect<T: Stream>(io: T, cfg: &ClientConfig) -> Result<Conn<T>, Error> {
    let slot = match claim() {
        Some(s) => s,
        None => {
            io.close()
            return Err(Error.Busy)
        }
    }
    var c: Conn<T> = Conn { io: io, slot: slot }
    match await client_handshake(&mut c.io, slot, cfg) {
        Ok(_) => Ok(c),
        Err(e) => {
            c.close()
            Err(e)
        }
    }
}

async fn client_handshake<T: Stream>(io: &mut T, slot: usize, cfg: &ClientConfig) -> Result<(), Error> {
    var rnd: [u8; 96] = [0; 96]
    await random(&mut rnd)
    var eph: [u8; 32] = [0; 32]
    var sid: [u8; 32] = [0; 32]
    for i in 0..32 {
        sid[i] = rnd[32 + i]
        eph[i] = rnd[64 + i]
    }
    let public = x25519_base(&eph)
    if cfg.host.len() > 255 {
        return Err(Error.Unsupported)
    }
    // ClientHello
    var m: [u8; 512] = [0; 512]
    var n: usize = 0
    w8(&mut m, &mut n, HT_CLIENT_HELLO as usize)
    w24(&mut m, &mut n, 0)
    w16(&mut m, &mut n, 0x0303)
    wb(&mut m, &mut n, &rnd[0..32])
    w8(&mut m, &mut n, 32)
    wb(&mut m, &mut n, &sid)
    w16(&mut m, &mut n, 2)
    w16(&mut m, &mut n, SUITE as usize)
    w8(&mut m, &mut n, 1)
    w8(&mut m, &mut n, 0)
    let sni = if cfg.host.len() > 0 { 9 + cfg.host.len() } else { 0 }
    w16(&mut m, &mut n, sni + 8 + 10 + 7 + 42)
    if sni > 0 {
        w16(&mut m, &mut n, 0x0000)
        w16(&mut m, &mut n, cfg.host.len() + 5)
        w16(&mut m, &mut n, cfg.host.len() + 3)
        w8(&mut m, &mut n, 0)
        w16(&mut m, &mut n, cfg.host.len())
        wb(&mut m, &mut n, cfg.host)
    }
    w16(&mut m, &mut n, 0x000a)    // supported_groups: x25519
    w16(&mut m, &mut n, 4)
    w16(&mut m, &mut n, 2)
    w16(&mut m, &mut n, GROUP_X25519 as usize)
    w16(&mut m, &mut n, 0x000d)    // signature_algorithms
    w16(&mut m, &mut n, 6)
    w16(&mut m, &mut n, 4)
    w16(&mut m, &mut n, SIG_P256 as usize)
    w16(&mut m, &mut n, SIG_ED25519 as usize)
    w16(&mut m, &mut n, 0x002b)    // supported_versions: TLS 1.3
    w16(&mut m, &mut n, 3)
    w8(&mut m, &mut n, 2)
    w16(&mut m, &mut n, 0x0304)
    w16(&mut m, &mut n, 0x0033)    // key_share
    w16(&mut m, &mut n, 38)
    w16(&mut m, &mut n, 36)
    w16(&mut m, &mut n, GROUP_X25519 as usize)
    w16(&mut m, &mut n, 32)
    wb(&mut m, &mut n, &public)
    var z: usize = 1
    w24(&mut m, &mut z, n - 4)
    (await put_hs(io, slot, &m[0..n]))?
    (await flush(io, slot, 1))?
    // ServerHello
    let (typ, start, len) = (await next_message(io, slot))?
    if typ != HT_SERVER_HELLO {
        return Err(await fail(io, slot, A_UNEXPECTED_MESSAGE, Error.Protocol))
    }
    let peer = match parse_server_hello(&mem.RXBUF[slot], start + 4, len, &sid) {
        Ok(k) => k,
        Err(a) => return Err(await fail(io, slot, a, if a == A_HANDSHAKE_FAILURE { Error.Unsupported } else { Error.Protocol })),
    }
    hear(slot, start, len)
    if mem.STATE[slot].at != mem.STATE[slot].end {
        return Err(await fail(io, slot, A_UNEXPECTED_MESSAGE, Error.Protocol))
    }
    let ecdhe = x25519(&eph, &peer)
    if x25519_is_zero(&ecdhe) {
        return Err(await fail(io, slot, A_ILLEGAL_PARAMETER, Error.Protocol))
    }
    let hs = handshake_secret(&ecdhe)
    let th1 = th_digest(&mem.STATE[slot].transcript)
    let c_hs = derive_secret(&hs, "c hs traffic", &th1)
    let s_hs = derive_secret(&hs, "s hs traffic", &th1)
    set_keys(&mut mem.STATE[slot].rd, &s_hs)
    // EncryptedExtensions
    let (t2, s2, l2) = (await next_message(io, slot))?
    if t2 != HT_ENCRYPTED_EXTENSIONS {
        return Err(await fail(io, slot, A_UNEXPECTED_MESSAGE, Error.Protocol))
    }
    hear(slot, s2, l2)
    // CertificateRequest, then Certificate
    let first = (await next_message(io, slot))?
    var t3 = first.0
    var s3 = first.1
    var l3 = first.2
    var asked = false
    if t3 == HT_CERTIFICATE_REQUEST {
        asked = true
        hear(slot, s3, l3)
        let next = (await next_message(io, slot))?
        t3 = next.0
        s3 = next.1
        l3 = next.2
    }
    if t3 != HT_CERTIFICATE {
        return Err(await fail(io, slot, A_UNEXPECTED_MESSAGE, Error.Protocol))
    }
    var leaf_alg: u8 = ALG_OTHER
    var leaf_key: [u8; 65] = [0; 65]
    match check_chain(&mem.RXBUF[slot], s3 + 4, l3, cfg) {
        Ok((alg, key)) => {
            leaf_alg = alg
            leaf_key = key
        }
        Err(a) => return Err(await fail(io, slot, a, if a == A_DECODE_ERROR { Error.Protocol } else { Error.Certificate })),
    }
    hear(slot, s3, l3)
    // CertificateVerify, over the transcript to the Certificate
    let content = cv_content(&th_digest(&mem.STATE[slot].transcript))
    let (t4, s4, l4) = (await next_message(io, slot))?
    if t4 != HT_CERTIFICATE_VERIFY || l4 < 4 {
        return Err(await fail(io, slot, A_UNEXPECTED_MESSAGE, Error.Protocol))
    }
    let rx = &mem.RXBUF[slot]
    let scheme = (rx[s4 + 4] as u16) << 8 | rx[s4 + 5] as u16
    let sl = (rx[s4 + 6] as usize) << 8 | rx[s4 + 7] as usize
    if sl + 4 != l4 {
        return Err(await fail(io, slot, A_DECODE_ERROR, Error.Protocol))
    }
    let sig = &rx[s4 + 8..s4 + 8 + sl]
    var good = false
    if scheme == SIG_P256 && leaf_alg == ALG_P256 {
        good = p256_verify_der(&leaf_key, &sha256_of(&content), sig)
    } else if scheme == SIG_ED25519 && leaf_alg == ALG_ED25519 && sl == 64 {
        var k: [u8; 32] = [0; 32]
        var s: [u8; 64] = [0; 64]
        for i in 0..32 {
            k[i] = leaf_key[i]
        }
        for i in 0..64 {
            s[i] = sig[i]
        }
        good = ed25519_verify(&k, &content, &s)
    } else {
        return Err(await fail(io, slot, A_ILLEGAL_PARAMETER, Error.Signature))
    }
    if !good {
        return Err(await fail(io, slot, A_DECRYPT_ERROR, Error.Signature))
    }
    hear(slot, s4, l4)
    // the server's Finished
    let want = finished_data(&s_hs, &th_digest(&mem.STATE[slot].transcript))
    let (t5, s5, l5) = (await next_message(io, slot))?
    if t5 != HT_FINISHED || l5 != 32 {
        return Err(await fail(io, slot, A_UNEXPECTED_MESSAGE, Error.Protocol))
    }
    if !ct_eq(&want, &mem.RXBUF[slot][s5 + 4..s5 + 36]) {
        return Err(await fail(io, slot, A_DECRYPT_ERROR, Error.Finished))
    }
    hear(slot, s5, l5)
    if mem.STATE[slot].at != mem.STATE[slot].end {
        return Err(await fail(io, slot, A_UNEXPECTED_MESSAGE, Error.Protocol))
    }
    let ms = master_secret(&hs)
    let th2 = th_digest(&mem.STATE[slot].transcript)
    let c_ap = derive_secret(&ms, "c ap traffic", &th2)
    let s_ap = derive_secret(&ms, "s ap traffic", &th2)
    // the client's flight: a CCS, an empty Certificate if one was asked
    // for, its Finished
    (await send_ccs(io))?
    set_keys(&mut mem.STATE[slot].wr, &c_hs)
    if asked {
        let none: [u8; 8] = [HT_CERTIFICATE, 0, 0, 4, 0, 0, 0, 0]
        (await put_hs(io, slot, &none))?
    }
    let vd = finished_data(&c_hs, &th_digest(&mem.STATE[slot].transcript))
    n = 0
    w8(&mut m, &mut n, HT_FINISHED as usize)
    w24(&mut m, &mut n, 32)
    wb(&mut m, &mut n, &vd)
    (await put_hs(io, slot, &m[0..n]))?
    (await flush(io, slot, 3))?
    set_keys(&mut mem.STATE[slot].wr, &c_ap)
    set_keys(&mut mem.STATE[slot].rd, &s_ap)
    mem.STATE[slot].ctype = 0
    Ok(())
}

// The server's Certificate message body d[start..start + len]: each
// certificate parsed, each signed by the next, the last vouched for by a
// trust anchor, the first naming cfg.host. The leaf's key and its kind,
// or the alert to send.
fn check_chain(d: &[u8], start: usize, len: usize, cfg: &ClientConfig) -> Result<(u8, [u8; 65]), u8> {
    var r = Rd { pos: start, end: start + len, bad: false }
    let ctx = r8(d, &mut r)
    let _ = rskip(&mut r, ctx)
    let ll = r24(d, &mut r)
    if r.bad || ll != r.end - r.pos || ll == 0 {
        return Err(A_DECODE_ERROR)
    }
    var key: [u8; 65] = [0; 65]
    var alg: u8 = ALG_OTHER
    // the previous certificate's DER, to check against this one's key
    var prev_at: usize = 0
    var prev_len: usize = 0
    var count: usize = 0
    while r.pos < r.end {
        let cl = r24(d, &mut r)
        let ca = rskip(&mut r, cl)
        let el = r16(d, &mut r)
        let _ = rskip(&mut r, el)
        if r.bad {
            return Err(A_DECODE_ERROR)
        }
        let cert = match x509_parse(&d[ca..ca + cl]) {
            Some(c) => c,
            None => return Err(A_BAD_CERTIFICATE),
        }
        if count == 0 {
            if cert.key_alg == ALG_OTHER {
                return Err(A_BAD_CERTIFICATE)
            }
            alg = cert.key_alg
            for i in 0..cert.key.len() {
                key[i] = cert.key[i]
            }
            if cfg.verify && cfg.host.len() > 0 && !x509_names(&cert, cfg.host) {
                return Err(A_BAD_CERTIFICATE)
            }
        } else if cfg.verify {
            // the one before must be signed by this one, a CA
            let below = match x509_parse(&d[prev_at..prev_at + prev_len]) {
                Some(c) => c,
                None => return Err(A_BAD_CERTIFICATE),
            }
            if !cert.ca || !bytes_eq(below.issuer, cert.subject) || !x509_signed_by(&below, cert.key_alg, cert.key) {
                return Err(A_BAD_CERTIFICATE)
            }
        }
        if cfg.verify && x509_anchored(&cert, cfg.anchors) {
            return Ok((alg, key))
        }
        prev_at = ca
        prev_len = cl
        count += 1
    }
    if cfg.verify {
        return Err(A_BAD_CERTIFICATE)
    }
    Ok((alg, key))
}

// ---- the connection: std.stream.Stream ---------------------------------------------

// Reads application data into the front of buf: Ok(n), n > 0, or Ok(0)
// once the peer sent close_notify. NewSessionTicket is passed over and a
// KeyUpdate followed (§4.6.3); anything else, or a record that does not
// open, ends the connection: Err(Reset).
pub async fn read<T: Stream>(c: &mut Conn<T>, buf: &mut [u8]) -> Result<usize, StreamError> {
    let slot = c.slot
    loop {
        let st = &mut mem.STATE[slot]
        if st.broken {
            return Err(StreamError.Reset)
        }
        if st.eof {
            return Ok(0)
        }
        if st.ctype == CT_APP && st.at < st.end {
            var k = st.end - st.at
            if k > buf.len() {
                k = buf.len()
            }
            for i in 0..k {
                buf[i] = mem.RXBUF[slot][st.at + i]
            }
            st.at += k
            return Ok(k)
        }
        if st.ctype == CT_HS && st.at < st.end {
            match await next_message(&mut c.io, slot) {
                Ok((typ, start, len)) => {
                    if typ == HT_KEY_UPDATE && len == 1 {
                        let req = mem.RXBUF[slot][start + 4]
                        let st = &mut mem.STATE[slot]
                        let next = next_secret(&st.rd.secret)
                        set_keys(&mut st.rd, &next)
                        if req == 1 {
                            let ku: [u8; 5] = [HT_KEY_UPDATE, 0, 0, 1, 0]
                            if (await put(&mut c.io, slot, CT_HS, &ku)).is_err() || (await flush(&mut c.io, slot, 3)).is_err() {
                                mem.STATE[slot].broken = true
                                return Err(StreamError.Reset)
                            }
                            let st = &mut mem.STATE[slot]
                            let wnext = next_secret(&st.wr.secret)
                            set_keys(&mut st.wr, &wnext)
                        }
                    } else if typ != HT_NEW_SESSION_TICKET {
                        let _ = await fail(&mut c.io, slot, A_UNEXPECTED_MESSAGE, Error.Protocol)
                        return Err(StreamError.Reset)
                    }
                }
                Err(_) => {
                    mem.STATE[slot].broken = true
                    return Err(StreamError.Reset)
                }
            }
            continue
        }
        match await next_record(&mut c.io, slot, 0) {
            Ok((ctype, n)) => {
                let st = &mut mem.STATE[slot]
                if ctype == CT_ALERT {
                    if n == 2 && mem.RXBUF[slot][6] == A_CLOSE_NOTIFY {
                        st.eof = true
                        return Ok(0)
                    }
                    st.alert = if n == 2 { mem.RXBUF[slot][6] } else { A_DECODE_ERROR }
                    st.broken = true
                    return Err(StreamError.Reset)
                }
                if ctype == CT_CCS {
                    let _ = await fail(&mut c.io, slot, A_UNEXPECTED_MESSAGE, Error.Protocol)
                    return Err(StreamError.Reset)
                }
                st.ctype = ctype
                st.at = 5
                st.end = 5 + n
            }
            Err(Error.Closed) => {
                // the stream ended without close_notify: a truncation
                mem.STATE[slot].broken = true
                return Err(StreamError.Reset)
            }
            Err(Error.Io) => {
                mem.STATE[slot].broken = true
                return Err(StreamError.Reset)
            }
            Err(_) => {
                let _ = await fail(&mut c.io, slot, A_BAD_RECORD_MAC, Error.Protocol)
                return Err(StreamError.Reset)
            }
        }
    }
}

// Writes all of data as application data, in records of TX_PLAIN bytes.
pub async fn write<T: Stream>(c: &mut Conn<T>, data: &[u8]) -> Result<(), StreamError> {
    let slot = c.slot
    if mem.STATE[slot].broken {
        return Err(StreamError.Reset)
    }
    if (await put(&mut c.io, slot, CT_APP, data)).is_err() || (await flush(&mut c.io, slot, 3)).is_err() {
        mem.STATE[slot].broken = true
        return Err(StreamError.Reset)
    }
    Ok(())
}

// Sends close_notify (§6.1): the peer's reads end with Ok(0). The
// connection is closed with close() after it.
pub async fn shutdown<T: Stream>(c: &mut Conn<T>) {
    let slot = c.slot
    if mem.STATE[slot].broken {
        return
    }
    let a: [u8; 2] = [1, A_CLOSE_NOTIFY]
    if (await put(&mut c.io, slot, CT_ALERT, &a)).is_ok() {
        let _ = await flush(&mut c.io, slot, 3)
    }
    mem.STATE[slot].broken = true
}

// Closes the stream under it and gives the slot back.
pub fn close<T: Stream>(c: Conn<T>) {
    let Conn { io, slot } = c
    release(slot)
    io.close()
}

// The alert that ended the connection, sent or received (0: none, or
// close_notify).
pub fn alert<T: Stream>(c: &Conn<T>) -> u8 { mem.STATE[c.slot].alert }
