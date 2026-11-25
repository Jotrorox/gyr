// mote: check --target rp2350
// std.tls's primitives (Phase 4 task 88, not finished: no record layer or
// handshake yet) type-check, and through test/ir_corpus.sh lower: each
// public entry called once.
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
    var r: [u8; 32] = [0; 32]
    var s: [u8; 32] = [0; 32]
    let p = tls.p256_ecdsa_sign_hash(&key, &d, &key, &mut r, &mut s)
    let pub_key = tls.p256_public_key(&key)
    var der: [u8; 72] = [0; 72]
    let n = tls.p256_ecdsa_sign_der(&key, "m", &key, &mut der)
    let v = tls.p256_ecdsa_verify(&key, "m", &der)
    OK = a && z && e && p && v && mac[0] == 0 && pub_key.is_some() && n.is_some()
}
