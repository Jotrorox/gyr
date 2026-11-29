// std.tls: X.509 certificates (RFC 5280 §4.1) as views over the bytes they
// came in, and the checks of a chain (docs/tls.md §6). The parser takes
// what TLS needs and walks past the rest: the signed part, the
// algorithms, issuer and subject as their DER, the validity's two times
// as written, the public key, basicConstraints' cA and subjectAltName's
// names. Keys and signatures it knows: ECDSA P-256 with SHA-256 and
// Ed25519; any other is ALG_OTHER, which no check accepts.

pub const ALG_OTHER: u8 = 0
pub const ALG_P256: u8 = 1        // id-ecPublicKey on prime256v1; ecdsa-with-SHA256
pub const ALG_ED25519: u8 = 2     // id-Ed25519, as key and as signature

// One certificate, every slice a view of `der`.
pub struct Cert {
    pub der: &[u8],           // the whole Certificate
    pub tbs: &[u8],           // tbsCertificate as signed: its tag, length and contents
    pub sig_alg: u8,          // signatureAlgorithm
    pub sig: &[u8],           // signatureValue's bits
    pub issuer: &[u8],        // the issuer Name, DER
    pub subject: &[u8],       // the subject Name, DER
    pub not_before: &[u8],    // the validity's times, as written (UTCTime or GeneralizedTime contents)
    pub not_after: &[u8],
    pub key_alg: u8,          // subjectPublicKeyInfo's algorithm
    pub key: &[u8],           // its key: 65 bytes for P-256 (uncompressed), 32 for Ed25519
    pub ca: bool,             // basicConstraints' cA
    pub names: &[u8],         // subjectAltName's GeneralNames contents; empty without one
}

const OID_ECDSA_SHA256: [u8; 8] = [0x2a, 0x86, 0x48, 0xce, 0x3d, 0x04, 0x03, 0x02]
const OID_ED25519: [u8; 3] = [0x2b, 0x65, 0x70]
const OID_EC_PUBLIC_KEY: [u8; 7] = [0x2a, 0x86, 0x48, 0xce, 0x3d, 0x02, 0x01]
const OID_P256: [u8; 8] = [0x2a, 0x86, 0x48, 0xce, 0x3d, 0x03, 0x01, 0x07]
const OID_SAN: [u8; 3] = [0x55, 0x1d, 0x11]
const OID_BASIC: [u8; 3] = [0x55, 0x1d, 0x13]

fn same(d: &[u8], t: &DerTlv, want: &[u8]) -> bool {
    if t.len != want.len() {
        return false
    }
    for i in 0..t.len {
        if d[t.start + i] != want[i] {
            return false
        }
    }
    true
}

// A signatureAlgorithm (AlgorithmIdentifier) at d[at..]: ALG_*, and where
// it ends. ecdsa-with-SHA256 has no parameters, Ed25519 none (RFC 5758
// §3.2, RFC 8410 §3).
fn sig_algorithm(d: &[u8], at: usize, end: usize) -> Option<(u8, usize)> {
    let a = match der_expect(d, at, end, 0x30) {
        Some(t) => t,
        None => return None,
    }
    let oid = match der_expect(d, a.start, a.end, 0x06) {
        Some(t) => t,
        None => return None,
    }
    var alg = ALG_OTHER
    if same(d, &oid, &OID_ECDSA_SHA256) && oid.end == a.end {
        alg = ALG_P256
    } else if same(d, &oid, &OID_ED25519) && oid.end == a.end {
        alg = ALG_ED25519
    }
    Some((alg, a.end))
}

// Parses a DER certificate; None when it is not one (or not DER).
pub fn x509_parse(der: &[u8]) -> Option<Cert> {
    var c = Cert {
        der: der,
        tbs: &der[0..0],
        sig_alg: ALG_OTHER,
        sig: &der[0..0],
        issuer: &der[0..0],
        subject: &der[0..0],
        not_before: &der[0..0],
        not_after: &der[0..0],
        key_alg: ALG_OTHER,
        key: &der[0..0],
        ca: false,
        names: &der[0..0],
    }
    let cert = match der_read(der, 0) {
        Some(t) => t,
        None => return None,
    }
    if cert.tag != 0x30 || cert.end != der.len() {
        return None
    }
    let tbs = match der_expect(der, cert.start, cert.end, 0x30) {
        Some(t) => t,
        None => return None,
    }
    c.tbs = &der[cert.start..tbs.end]
    // signatureAlgorithm, signatureValue
    let (alg, after) = match sig_algorithm(der, tbs.end, cert.end) {
        Some(x) => x,
        None => return None,
    }
    c.sig_alg = alg
    let bits = match der_expect(der, after, cert.end, 0x03) {
        Some(t) => t,
        None => return None,
    }
    if bits.end != cert.end || bits.len < 1 || der[bits.start] != 0 {
        return None
    }
    c.sig = &der[bits.start + 1..bits.end]
    // tbsCertificate: [0] version, serialNumber, signature, issuer,
    // validity, subject, subjectPublicKeyInfo, then [1] [2] [3]
    var at = tbs.start
    match der_read(der, at) {
        Some(t) => if t.tag == 0xa0 { at = t.end },
        None => return None,
    }
    let serial = match der_expect(der, at, tbs.end, 0x02) {
        Some(t) => t,
        None => return None,
    }
    let (inner, after_alg) = match sig_algorithm(der, serial.end, tbs.end) {
        Some(x) => x,
        None => return None,
    }
    if inner != alg {
        return None   // RFC 5280 §4.1.1.2: the two must be the same
    }
    let issuer = match der_expect(der, after_alg, tbs.end, 0x30) {
        Some(t) => t,
        None => return None,
    }
    c.issuer = &der[after_alg..issuer.end]
    let validity = match der_expect(der, issuer.end, tbs.end, 0x30) {
        Some(t) => t,
        None => return None,
    }
    let nb = match der_read(der, validity.start) {
        Some(t) => t,
        None => return None,
    }
    let na = match der_read(der, nb.end) {
        Some(t) => t,
        None => return None,
    }
    if (nb.tag != 0x17 && nb.tag != 0x18) || (na.tag != 0x17 && na.tag != 0x18) || na.end != validity.end {
        return None
    }
    c.not_before = &der[nb.start..nb.end]
    c.not_after = &der[na.start..na.end]
    let subject = match der_expect(der, validity.end, tbs.end, 0x30) {
        Some(t) => t,
        None => return None,
    }
    c.subject = &der[validity.end..subject.end]
    // subjectPublicKeyInfo: SEQUENCE { AlgorithmIdentifier, BIT STRING }
    let spki = match der_expect(der, subject.end, tbs.end, 0x30) {
        Some(t) => t,
        None => return None,
    }
    let ka = match der_expect(der, spki.start, spki.end, 0x30) {
        Some(t) => t,
        None => return None,
    }
    let koid = match der_expect(der, ka.start, ka.end, 0x06) {
        Some(t) => t,
        None => return None,
    }
    let kbits = match der_expect(der, ka.end, spki.end, 0x03) {
        Some(t) => t,
        None => return None,
    }
    if kbits.len < 1 || der[kbits.start] != 0 {
        return None
    }
    let key = &der[kbits.start + 1..kbits.end]
    if same(der, &koid, &OID_EC_PUBLIC_KEY) {
        match der_expect(der, koid.end, ka.end, 0x06) {
            Some(curve) => if same(der, &curve, &OID_P256) && key.len() == 65 {
                c.key_alg = ALG_P256
            },
            None => {}
        }
    } else if same(der, &koid, &OID_ED25519) && koid.end == ka.end && key.len() == 32 {
        c.key_alg = ALG_ED25519
    }
    c.key = key
    // the optional [1], [2] and [3]: extensions are in [3]
    at = spki.end
    while at < tbs.end {
        let t = match der_read(der, at) {
            Some(t) => t,
            None => return None,
        }
        if t.end > tbs.end {
            return None
        }
        if t.tag == 0xa3 {
            let exts = match der_expect(der, t.start, t.end, 0x30) {
                Some(e) => e,
                None => return None,
            }
            var e = exts.start
            while e < exts.end {
                let ext = match der_expect(der, e, exts.end, 0x30) {
                    Some(x) => x,
                    None => return None,
                }
                let id = match der_expect(der, ext.start, ext.end, 0x06) {
                    Some(x) => x,
                    None => return None,
                }
                var v = id.end
                match der_read(der, v) {
                    Some(b) => if b.tag == 0x01 { v = b.end },
                    None => return None,
                }
                let val = match der_expect(der, v, ext.end, 0x04) {
                    Some(x) => x,
                    None => return None,
                }
                if same(der, &id, &OID_SAN) {
                    match der_expect(der, val.start, val.end, 0x30) {
                        Some(g) => { c.names = &der[g.start..g.end] }
                        None => return None,
                    }
                } else if same(der, &id, &OID_BASIC) {
                    match der_expect(der, val.start, val.end, 0x30) {
                        Some(bc) => match der_read(der, bc.start) {
                            Some(f) => if f.tag == 0x01 && f.end <= bc.end && f.len == 1 && der[f.start] != 0 {
                                c.ca = true
                            },
                            None => {}
                        },
                        None => return None,
                    }
                }
                e = ext.end
            }
        }
        at = t.end
    }
    Some(c)
}

// Whether cert's signature verifies under an issuer's key of kind alg.
pub fn x509_signed_by(cert: &Cert, alg: u8, key: &[u8]) -> bool {
    if cert.sig_alg != alg {
        return false
    }
    if alg == ALG_P256 {
        return p256_verify_der(key, &sha256_of(cert.tbs), cert.sig)
    }
    if alg == ALG_ED25519 && key.len() == 32 && cert.sig.len() == 64 {
        var k: [u8; 32] = [0; 32]
        var s: [u8; 64] = [0; 64]
        for i in 0..32 {
            k[i] = key[i]
        }
        for i in 0..64 {
            s[i] = cert.sig[i]
        }
        return ed25519_verify(&k, cert.tbs, &s)
    }
    false
}

fn lower(b: u8) -> u8 { if b >= 0x41 && b <= 0x5a { b + 32 } else { b } }

// A DNS name against a pattern of subjectAltName (RFC 6125 §6.4): equal
// but for case, or "*." and one label of the name in its place.
fn name_match(pattern: &[u8], host: &[u8]) -> bool {
    var p: usize = 0
    var h: usize = 0
    if pattern.len() > 2 && pattern[0] == 0x2a && pattern[1] == 0x2e {
        while h < host.len() && host[h] != 0x2e {
            h += 1
        }
        if h == 0 || h == host.len() {
            return false
        }
        p = 1
    }
    if pattern.len() - p != host.len() - h {
        return false
    }
    while p < pattern.len() {
        if lower(pattern[p]) != lower(host[h]) {
            return false
        }
        p += 1
        h += 1
    }
    true
}

// Whether the certificate names host among its subjectAltName's dNSNames
// (the subject's common name is not looked at, RFC 6125 §6.4.4).
pub fn x509_names(cert: &Cert, host: &[u8]) -> bool {
    let d = cert.names
    var at: usize = 0
    while at < d.len() {
        let t = match der_read(d, at) {
            Some(t) => t,
            None => return false,
        }
        if t.tag == 0x82 && name_match(&d[t.start..t.end], host) {
            return true
        }
        at = t.end
    }
    false
}

// Whether two byte strings are the same.
fn bytes_eq(a: &[u8], b: &[u8]) -> bool {
    if a.len() != b.len() {
        return false
    }
    for i in 0..a.len() {
        if a[i] != b[i] {
            return false
        }
    }
    true
}

// The largest trust anchor, in bytes.
pub const ANCHOR_MAX: usize = 2048

// Whether a certificate is vouched for by a trust anchor of `anchors`
// (DER certificates one after another): it is one of them, byte for
// byte, or one of them is its issuer by name and its signature verifies
// under that one's key.
pub fn x509_anchored(cert: &Cert, anchors: &flash [u8]) -> bool {
    var at: usize = 0
    while at < anchors.len() {
        let t = match der_read(anchors, at) {
            Some(t) => t,
            None => return false,
        }
        let der = &anchors[at..t.end]
        if bytes_eq(der, cert.der) {
            return true
        }
        // parsed from a copy: the views of a Cert are of RAM
        if der.len() > ANCHOR_MAX {
            return false
        }
        var copy: [u8; ANCHOR_MAX] = [0; ANCHOR_MAX]
        for i in 0..der.len() {
            copy[i] = der[i]
        }
        match x509_parse(&copy[0..der.len()]) {
            Some(a) => if bytes_eq(a.subject, cert.issuer) && x509_signed_by(cert, a.key_alg, a.key) {
                return true
            },
            None => {}
        }
        at = t.end
    }
    false
}
