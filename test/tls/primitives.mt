// mote: check --target rp2350
// std.tls's public functions type-check on a part, and through
// test/ir_corpus.sh lower: each called once (the vectors are
// test/tls/vectors/ and std/tls/tests/, docs/tls.md §9).
use std.tls

static var OK: bool = false

fn main() {
    let key: [u8; 32] = [7; 32]
    let nonce: [u8; 12] = [1; 12]
    var buf: [u8; 16] = [0; 16]
    let tag = tls.aead_seal_in_place(&key, &nonce, "aad", &mut buf)
    let a = tls.aead_open_in_place(&key, &nonce, "aad", &mut buf, &tag)
    let mac = tls.poly1305_mac(&key, "msg")
    let prk = tls.hkdf_extract("salt", "ikm")
    let d = tls.derive_secret(&prk, "derived", &prk)
    let pk = tls.x25519_base(&key)
    let z = tls.x25519_is_zero(&pk)
    let epk = tls.ed25519_public_key(&key)
    let sig = tls.ed25519_sign(&key, "m")
    let e = tls.ed25519_verify(&epk, "m", &sig)
    let pub_key = tls.p256_public_key(&key)
    let rs = tls.p256_sign(&key, &d)
    var der: [u8; 72] = [0; 72]
    var v = false
    match rs {
        Some(x) => {
            let n = tls.p256_sig_der(&x, &mut der)
            match pub_key {
                Some(q) => { v = tls.p256_verify_der(&q, &d, &der[0..n]) }
                None => {}
            }
        }
        None => {}
    }
    let c = tls.x509_parse(&der)
    let k = tls.key_from_der(&der)
    OK = a && z && e && v && mac[0] == 0 && c.is_none() && k.is_none()
}
