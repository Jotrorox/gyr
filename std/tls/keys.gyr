// std.tls: a private key from the DER an OpenSSL-style tool writes (docs/tls.md
// §3): PKCS#8's PrivateKeyInfo (RFC 5208, RFC 5958) holding an Ed25519
// key (RFC 8410 §7) or a P-256 one, or SEC 1's ECPrivateKey (RFC 5915)
// alone. What it makes is the wire struct Key, which a program keeps in a
// credentials file and loads with from_bytes; the public half is worked
// out here, never taken on trust.

const OID_KEY_ED25519: [u8; 3] = [0x2b, 0x65, 0x70]
const OID_KEY_EC: [u8; 7] = [0x2a, 0x86, 0x48, 0xce, 0x3d, 0x02, 0x01]
const OID_KEY_P256: [u8; 8] = [0x2a, 0x86, 0x48, 0xce, 0x3d, 0x03, 0x01, 0x07]

fn is_oid(d: &[u8], t: &DerTlv, want: &[u8]) -> bool {
    if t.tag != 0x06 || t.len != want.len() {
        return false
    }
    for i in 0..t.len {
        if d[t.start + i] != want[i] {
            return false
        }
    }
    true
}

// The Key of a P-256 scalar of 32 bytes.
fn p256_key(d: &[u8], at: usize) -> Option<Key> {
    var k = Key { kind: KEY_P256, secret: [0; 32], public: [0; 65] }
    for i in 0..32 {
        k.secret[i] = d[at + i]
    }
    match p256_public_key(&k.secret) {
        Some(p) => {
            k.public = p
            Some(k)
        }
        None => None,
    }
}

// SEC 1's ECPrivateKey at d[t.start..t.end]: version 1, the scalar.
fn ec_private_key(d: &[u8], t: &DerTlv) -> Option<Key> {
    let v = match der_expect(d, t.start, t.end, 0x02) {
        Some(v) => v,
        None => return None,
    }
    if v.len != 1 || d[v.start] != 1 {
        return None
    }
    match der_expect(d, v.end, t.end, 0x04) {
        Some(s) => if s.len == 32 { p256_key(d, s.start) } else { None },
        None => None,
    }
}

// The key of a PKCS#8 PrivateKeyInfo or a SEC 1 ECPrivateKey, DER.
pub fn key_from_der(d: &[u8]) -> Option<Key> {
    let top = match der_read(d, 0) {
        Some(t) => t,
        None => return None,
    }
    if top.tag != 0x30 || top.end != d.len() {
        return None
    }
    let v = match der_expect(d, top.start, top.end, 0x02) {
        Some(v) => v,
        None => return None,
    }
    if v.len == 1 && d[v.start] == 1 {
        match der_read(d, v.end) {
            Some(t) => if t.tag == 0x04 { return ec_private_key(d, &top) },
            None => return None,
        }
    }
    if v.len != 1 || d[v.start] > 1 {
        return None
    }
    let alg = match der_expect(d, v.end, top.end, 0x30) {
        Some(a) => a,
        None => return None,
    }
    let oid = match der_read(d, alg.start) {
        Some(o) => o,
        None => return None,
    }
    let pk = match der_expect(d, alg.end, top.end, 0x04) {
        Some(p) => p,
        None => return None,
    }
    if is_oid(d, &oid, &OID_KEY_ED25519) {
        // CurvePrivateKey ::= OCTET STRING, inside the OCTET STRING
        let inner = match der_expect(d, pk.start, pk.end, 0x04) {
            Some(i) => i,
            None => return None,
        }
        if inner.len != 32 {
            return None
        }
        var k = Key { kind: KEY_ED25519, secret: [0; 32], public: [0; 65] }
        for i in 0..32 {
            k.secret[i] = d[inner.start + i]
        }
        let p = ed25519_public_key(&k.secret)
        for i in 0..32 {
            k.public[i] = p[i]
        }
        return Some(k)
    }
    if is_oid(d, &oid, &OID_KEY_EC) {
        match der_read(d, oid.end) {
            Some(c) => if !is_oid(d, &c, &OID_KEY_P256) { return None },
            None => return None,
        }
        let ec = match der_expect(d, pk.start, pk.end, 0x30) {
            Some(e) => e,
            None => return None,
        }
        return ec_private_key(d, &ec)
    }
    None
}

// Credentials from a key and a chain (DER certificates one after
// another, the server's own first); None when the key is not one or the
// chain is longer than CHAIN_MAX.
pub fn credentials(key_der: &[u8], chain: &[u8]) -> Option<Credentials> {
    let key = match key_from_der(key_der) {
        Some(k) => k,
        None => return None,
    }
    if chain.len() > CHAIN_MAX {
        return None
    }
    var c = Credentials { key: key, chain: [] }
    // the bytes after the chain are zeros, so that a file of the struct's
    // bytes is the same each time it is made
    for _ in 0..CHAIN_MAX {
        c.chain.push(0)
    }
    c.chain.clear()
    for b in chain {
        c.chain.push(b)
    }
    Some(c)
}
