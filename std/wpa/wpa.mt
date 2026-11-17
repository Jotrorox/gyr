// std.wpa: a WPA2-PSK station's supplicant (docs/wifi.md §5): the
// passphrase's PMK, the 4-way handshake and the group key handshake of
// IEEE 802.11-2020 §12.7, with CCMP as the pairwise and the group cipher.
// Plain functions over bytes: no executor, no driver, no C, so `mote
// test` runs them (std/wpa/tests/), and a Wi-Fi driver's glue
// (hal.arch.riscv.esp_wifi) hands each EAPOL-Key frame it receives to
// rx() and does what rx() answers: send the frame it made, install a key,
// say the link is up.
//
//     var sm = wpa.new(pmk, own_mac)                // pmk = wpa.pmk(psk, ssid)
//     wpa.begin(&mut sm, ap_mac, snonce)            // at association
//     let what = wpa.rx(&mut sm, eapol_frame)       // each frame from the AP
//     if what & wpa.SEND != 0 { … sm.out[0..sm.out_len] … }
//
// The primitives are written from their standards and tested against
// their vectors: SHA-1 (FIPS 180-4), HMAC (RFC 2104, RFC 2202's vectors),
// PBKDF2 (RFC 8018 §5.2, RFC 6070's vectors, IEEE 802.11-2020 J.4's PSK
// vectors), the PRF (IEEE 802.11-2020 §12.7.1.2, J.3's vectors) and AES
// key unwrap (RFC 3394 §2.2.2, its §4.1 vector) over std.crypto.aes128.

use std.crypto.aes128 as aes

// ---- SHA-1 (FIPS 180-4 §6.1) -----------------------------------------------------

// The compression function (FIPS 180-4 §6.1.2), its 80 rounds in the
// four stages (Ch, Parity, Maj, Parity), the schedule kept as its last
// sixteen words; rotations by constants, written out.
#[checkfree]
fn sha1_block(h: &mut [u32; 5], block: &[u8; 64]) {
    var w: [u32; 16] = [0; 16]
    for i in 0..16 {
        w[i] = (block[i * 4] as u32) << 24 | (block[i * 4 + 1] as u32) << 16 | (block[i * 4 + 2] as u32) << 8 | block[i * 4 + 3] as u32
    }
    var a = h[0]
    var b = h[1]
    var c = h[2]
    var d = h[3]
    var e = h[4]
    for i in 0..80 {
        var x = w[i & 15]
        if i >= 16 {
            let y = w[(i + 13) & 15] ^ w[(i + 8) & 15] ^ w[(i + 2) & 15] ^ x
            x = (y << 1) | (y >> 31)
            w[i & 15] = x
        }
        var f: u32 = b ^ c ^ d
        var k: u32 = 0xCA62_C1D6
        if i < 20 {
            f = (b & c) | (~b & d)
            k = 0x5A82_7999
        } else if i < 40 {
            k = 0x6ED9_EBA1
        } else if i < 60 {
            f = (b & c) | (b & d) | (c & d)
            k = 0x8F1B_BCDC
        }
        let t = ((a << 5) | (a >> 27)) +% f +% e +% k +% x
        e = d
        d = c
        c = (b << 30) | (b >> 2)
        b = a
        a = t
    }
    h[0] = h[0] +% a
    h[1] = h[1] +% b
    h[2] = h[2] +% c
    h[3] = h[3] +% d
    h[4] = h[4] +% e
}

// A SHA-1 in progress: the hash value, a block not yet whole, the bytes
// taken.
pub struct Sha1 {
    h: [u32; 5],
    buf: [u8; 64],
    fill: u8,
    len: u32,
}

const SHA1_H0: [u32; 5] = [0x6745_2301, 0xEFCD_AB89, 0x98BA_DCFE, 0x1032_5476, 0xC3D2_E1F0]

pub fn sha1() -> Sha1 { Sha1 { h: SHA1_H0, buf: [0; 64], fill: 0, len: 0 } }

pub fn sha1_update(s: &mut Sha1, data: &[u8]) {
    for b in data {
        s.buf[s.fill & 63] = b
        s.fill = (s.fill & 63) + 1
        if s.fill == 64 {
            sha1_block(&mut s.h, &s.buf)
            s.fill = 0
        }
    }
    s.len = s.len +% data.len() as u32
}

pub fn sha1_finish(s: &mut Sha1) -> [u8; 20] {
    let len = s.len
    let one: [u8; 1] = [0x80]
    let zero: [u8; 1] = [0]
    sha1_update(s, &one)
    while s.fill != 56 {
        sha1_update(s, &zero)
    }
    let tail: [u8; 8] = [0, 0, 0, (len >> 29) as u8, (len >> 21) as u8, (len >> 13) as u8, (len >> 5) as u8, (len << 3) as u8]
    sha1_update(s, &tail)
    var out: [u8; 20] = [0; 20]
    for i in 0..5 {
        out[i * 4] = (s.h[i] >> 24) as u8
        out[i * 4 + 1] = (s.h[i] >> 16) as u8
        out[i * 4 + 2] = (s.h[i] >> 8) as u8
        out[i * 4 + 3] = s.h[i] as u8
    }
    out
}

// ---- HMAC-SHA1 (RFC 2104) --------------------------------------------------------------

// The keyed state: inner and outer pads' hashes begun, so a key is
// hashed once however many messages it MACs (PBKDF2's 4096).
pub struct Hmac {
    inner: Sha1,
    outer: Sha1,
}

pub fn hmac(key: &[u8]) -> Hmac {
    var k: [u8; 64] = [0; 64]
    if key.len() > 64 {
        var s = sha1()
        sha1_update(&mut s, key)
        let d = sha1_finish(&mut s)
        for i in 0..20 {
            k[i] = d[i]
        }
    } else {
        var i: usize = 0
        while i < key.len() {
            k[i] = key[i]
            i += 1
        }
    }
    var ip: [u8; 64] = [0; 64]
    var op: [u8; 64] = [0; 64]
    for i in 0..64 {
        ip[i] = k[i] ^ 0x36
        op[i] = k[i] ^ 0x5C
    }
    var h = Hmac { inner: sha1(), outer: sha1() }
    sha1_update(&mut h.inner, &ip)
    sha1_update(&mut h.outer, &op)
    h
}

// The MAC of a message given in up to three parts (the PRF's and the
// MIC's shapes), the keyed state left as it was.
pub fn hmac3(key: &Hmac, a: &[u8], b: &[u8], c: &[u8]) -> [u8; 20] {
    var i = key.inner
    sha1_update(&mut i, a)
    sha1_update(&mut i, b)
    sha1_update(&mut i, c)
    let d = sha1_finish(&mut i)
    var o = key.outer
    sha1_update(&mut o, &d)
    sha1_finish(&mut o)
}

// HMAC-SHA1 of a 20-byte message (PBKDF2's U_i): each of the two hashes
// is one block, padded here (the message, 0x80, zeros, the length of pad
// and message, 672 bits), compressed from the keyed state's words.
fn hmac20(key: &Hmac, m: &[u8; 20]) -> [u8; 20] {
    var b: [u8; 64] = [0; 64]
    for i in 0..20 {
        b[i] = m[i]
    }
    b[20] = 0x80
    b[62] = 0x02
    b[63] = 0xA0
    var h = key.inner.h
    sha1_block(&mut h, &b)
    for i in 0..5 {
        b[i * 4] = (h[i] >> 24) as u8
        b[i * 4 + 1] = (h[i] >> 16) as u8
        b[i * 4 + 2] = (h[i] >> 8) as u8
        b[i * 4 + 3] = h[i] as u8
    }
    var g = key.outer.h
    sha1_block(&mut g, &b)
    var r: [u8; 20] = [0; 20]
    for i in 0..5 {
        r[i * 4] = (g[i] >> 24) as u8
        r[i * 4 + 1] = (g[i] >> 16) as u8
        r[i * 4 + 2] = (g[i] >> 8) as u8
        r[i * 4 + 3] = g[i] as u8
    }
    r
}

// ---- PBKDF2-HMAC-SHA1 (RFC 8018 §5.2) and the PMK (IEEE 802.11-2020 J.4.1) ----------------

// dk.len() bytes of key from the password and the salt, 1 ≤ iterations;
// the salt at most 64 bytes (an SSID is at most 32).
pub fn pbkdf2(password: &[u8], salt: &[u8], iterations: u32, dk: &mut [u8]) {
    let key = hmac(password)
    var block: u32 = 1
    var at: usize = 0
    while at < dk.len() {
        let be: [u8; 4] = [(block >> 24) as u8, (block >> 16) as u8, (block >> 8) as u8, block as u8]
        var u = hmac3(&key, salt, &be, &[])
        var t = u
        var n: u32 = 1
        while n < iterations {
            u = hmac20(&key, &u)
            for i in 0..20 {
                t[i] = t[i] ^ u[i]
            }
            n += 1
        }
        var i: usize = 0
        while i < 20 && at < dk.len() {
            dk[at] = t[i]
            at += 1
            i += 1
        }
        block += 1
    }
}

// The PMK of a WPA2-PSK network: PBKDF2 of the passphrase (8 to 63
// characters) and the SSID, 4096 iterations, 256 bits.
pub fn pmk(passphrase: &[u8], ssid: &[u8]) -> [u8; 32] {
    var k: [u8; 32] = [0; 32]
    pbkdf2(passphrase, ssid, 4096, &mut k)
    k
}

// ---- the PRF (IEEE 802.11-2020 §12.7.1.2) -------------------------------------------------

// PRF-n(K, A, B): out.len() bytes of HMAC-SHA1(K, A || 0 || B || i) for
// i = 0, 1, …
pub fn prf(k: &[u8], label: &[u8], data: &[u8], out: &mut [u8]) {
    let key = hmac(k)
    var at: usize = 0
    var i: u8 = 0
    while at < out.len() {
        let z: [u8; 1] = [0]
        let ib: [u8; 1] = [i]
        var inner = key.inner
        sha1_update(&mut inner, label)
        sha1_update(&mut inner, &z)
        sha1_update(&mut inner, data)
        sha1_update(&mut inner, &ib)
        let d = sha1_finish(&mut inner)
        var o = key.outer
        sha1_update(&mut o, &d)
        let r = sha1_finish(&mut o)
        var j: usize = 0
        while j < 20 && at < out.len() {
            out[at] = r[j]
            at += 1
            j += 1
        }
        i += 1
    }
}

// ---- AES key unwrap (RFC 3394 §2.2.2) ------------------------------------------------------

// Unwraps `wrapped` (n + 1 64-bit blocks, n ≥ 2) under the 128-bit kek
// into out (n blocks): false when the lengths do not fit or the integrity
// check value is not A6A6A6A6A6A6A6A6 (out is then left zeroed).
pub fn unwrap(kek: &[u8; 16], wrapped: &[u8], out: &mut [u8]) -> bool {
    if wrapped.len() % 8 != 0 || wrapped.len() < 24 || out.len() < wrapped.len() - 8 {
        return false
    }
    let n = wrapped.len() / 8 - 1
    let c = aes.new(kek)
    var a: [u8; 8] = [0; 8]
    for i in 0..8 {
        a[i] = wrapped[i]
    }
    var i: usize = 0
    while i < n * 8 {
        out[i] = wrapped[i + 8]
        i += 1
    }
    var j: usize = 6
    while j > 0 {
        j -= 1
        var r = n
        while r > 0 {
            let t = (n * j + r) as u32
            var b: [u8; 16] = [0; 16]
            for x in 0..8 {
                b[x] = a[x]
                b[8 + x] = out[(r - 1) * 8 + x]
            }
            b[4] = b[4] ^ (t >> 24) as u8
            b[5] = b[5] ^ (t >> 16) as u8
            b[6] = b[6] ^ (t >> 8) as u8
            b[7] = b[7] ^ t as u8
            aes.decrypt_block(&c, &mut b)
            for x in 0..8 {
                a[x] = b[x]
                out[(r - 1) * 8 + x] = b[8 + x]
            }
            r -= 1
        }
    }
    var ok = true
    for x in 0..8 {
        if a[x] != 0xA6 {
            ok = false
        }
    }
    if !ok {
        var z: usize = 0
        while z < n * 8 {
            out[z] = 0
            z += 1
        }
    }
    ok
}

// ---- elements: the RSN element a station sends, and the parse of an AP's ---------------------

// The station's RSN element (IEEE 802.11-2020 §9.4.2.24): version 1,
// CCMP as the group and the one pairwise cipher, PSK as the one AKM, no
// capabilities. In the association request and in message 2.
pub const RSN_IE: [u8; 22] = [
    0x30, 20, 1, 0,
    0x00, 0x0F, 0xAC, 4,
    1, 0, 0x00, 0x0F, 0xAC, 4,
    1, 0, 0x00, 0x0F, 0xAC, 2,
    0, 0,
]

// What a WPA or RSN element of a beacon offers, as ESP-IDF's
// wifi_wpa_ie_t has it: proto (hostap's WPA_PROTO_WPA 1, WPA_PROTO_RSN 2),
// the pairwise and group ciphers as wifi_cipher_type_t, the AKMs as
// hostap's WPA_KEY_MGMT_* bits, the RSN capabilities, the PMKIDs' count
// and the offset of the first in the element, the management group
// cipher.
pub struct Ie {
    pub proto: u32,
    pub pairwise: u32,
    pub group: u32,
    pub key_mgmt: u32,
    pub caps: u32,
    pub pmkids: u32,
    pub pmkid_at: u32,
    pub mgmt_group: u32,
}

// wifi_cipher_type_t (esp_wifi_types_generic.h)
pub const CIPHER_NONE: u32 = 0
pub const CIPHER_WEP40: u32 = 1
pub const CIPHER_WEP104: u32 = 2
pub const CIPHER_TKIP: u32 = 3
pub const CIPHER_CCMP: u32 = 4
pub const CIPHER_TKIP_CCMP: u32 = 5
pub const CIPHER_AES_CMAC128: u32 = 6
pub const CIPHER_GCMP: u32 = 8
pub const CIPHER_GCMP256: u32 = 9
pub const CIPHER_AES_GMAC128: u32 = 10
pub const CIPHER_AES_GMAC256: u32 = 11
pub const CIPHER_UNKNOWN: u32 = 12

// hostap's WPA_KEY_MGMT_* (src/common/defs.h) for the AKM suites of
// IEEE 802.11-2020 Table 9-151, by suite type
pub const AKM_8021X: u32 = 1 << 0
pub const AKM_PSK: u32 = 1 << 1
pub const AKM_FT_8021X: u32 = 1 << 5
pub const AKM_FT_PSK: u32 = 1 << 6
pub const AKM_8021X_SHA256: u32 = 1 << 7
pub const AKM_PSK_SHA256: u32 = 1 << 8
pub const AKM_SAE: u32 = 1 << 10
pub const AKM_FT_SAE: u32 = 1 << 11
pub const AKM_OWE: u32 = 1 << 22

// cipher suite type → wifi_cipher_type_t (Table 9-149: 1 WEP-40, 2 TKIP,
// 4 CCMP-128, 5 WEP-104, 6 BIP-CMAC-128, 8 GCMP-128, 9 GCMP-256, 11
// BIP-GMAC-128, 12 BIP-GMAC-256)
fn cipher_of(t: u8) -> u32 {
    match t {
        0 => CIPHER_NONE,
        1 => CIPHER_WEP40,
        2 => CIPHER_TKIP,
        4 => CIPHER_CCMP,
        5 => CIPHER_WEP104,
        6 => CIPHER_AES_CMAC128,
        8 => CIPHER_GCMP,
        9 => CIPHER_GCMP256,
        11 => CIPHER_AES_GMAC128,
        12 => CIPHER_AES_GMAC256,
        _ => CIPHER_UNKNOWN,
    }
}

fn akm_of(t: u8) -> u32 {
    match t {
        1 => AKM_8021X,
        2 => AKM_PSK,
        3 => AKM_FT_8021X,
        4 => AKM_FT_PSK,
        5 => AKM_8021X_SHA256,
        6 => AKM_PSK_SHA256,
        8 => AKM_SAE,
        9 => AKM_FT_SAE,
        18 => AKM_OWE,
        _ => 0,
    }
}

// A list of pairwise ciphers as one wifi_cipher_type_t: TKIP and CCMP
// together are TKIP_CCMP, else the strongest named.
fn merge(have: u32, c: u32) -> u32 {
    if have == CIPHER_NONE || have == CIPHER_UNKNOWN {
        c
    } else if (have == CIPHER_TKIP && c == CIPHER_CCMP) || (have == CIPHER_CCMP && c == CIPHER_TKIP) {
        CIPHER_TKIP_CCMP
    } else if c == CIPHER_CCMP || c == CIPHER_GCMP || c == CIPHER_GCMP256 {
        if have == CIPHER_TKIP_CCMP { have } else { c }
    } else {
        have
    }
}

// The element e (its ID first: 0x30 RSN, 0xDD the vendor element of WPA,
// 00-50-F2 type 1). None when it is neither or is cut short; fields an
// element leaves out take the standard's defaults (CCMP and PSK for RSN,
// TKIP and PSK for WPA).
pub fn parse_ie(e: &[u8]) -> Option<Ie> {
    if e.len() < 2 || (e[1] as usize) + 2 > e.len() {
        return None
    }
    let end = e[1] as usize + 2
    var at: usize = 0
    var oui: [u8; 3] = [0x00, 0x0F, 0xAC]
    var ie = Ie { proto: 2, pairwise: CIPHER_CCMP, group: CIPHER_CCMP, key_mgmt: AKM_PSK, caps: 0, pmkids: 0, pmkid_at: 0, mgmt_group: CIPHER_AES_CMAC128 }
    if e[0] == 0x30 {
        at = 4   // ID, length, version
        if end < 4 || e[2] != 1 || e[3] != 0 {
            return None
        }
    } else if e[0] == 0xDD {
        if end < 8 || e[2] != 0x00 || e[3] != 0x50 || e[4] != 0xF2 || e[5] != 1 || e[6] != 1 || e[7] != 0 {
            return None
        }
        at = 8
        oui = [0x00, 0x50, 0xF2]
        ie.proto = 1
        ie.pairwise = CIPHER_TKIP
        ie.group = CIPHER_TKIP
        ie.mgmt_group = CIPHER_NONE
    } else {
        return None
    }
    // a suite: the OUI, then its type
    if at + 4 <= end {
        if e[at] != oui[0] || e[at + 1] != oui[1] || e[at + 2] != oui[2] {
            return None
        }
        ie.group = cipher_of(e[at + 3])
        at += 4
    }
    if at + 2 <= end {
        let n = e[at] as usize | (e[at + 1] as usize) << 8
        at += 2
        if at + 4 * n > end || n == 0 {
            return None
        }
        var c = CIPHER_NONE
        for k in 0..n {
            c = merge(c, cipher_of(e[at + 4 * k + 3]))
        }
        ie.pairwise = c
        at += 4 * n
    }
    if at + 2 <= end {
        let n = e[at] as usize | (e[at + 1] as usize) << 8
        at += 2
        if at + 4 * n > end || n == 0 {
            return None
        }
        var m: u32 = 0
        for k in 0..n {
            m |= akm_of(e[at + 4 * k + 3])
        }
        ie.key_mgmt = m
        at += 4 * n
    }
    if ie.proto == 2 && at + 2 <= end {
        ie.caps = e[at] as u32 | (e[at + 1] as u32) << 8
        at += 2
        if at + 2 <= end {
            let n = e[at] as usize | (e[at + 1] as usize) << 8
            at += 2
            if at + 16 * n > end {
                return None
            }
            ie.pmkids = n as u32
            ie.pmkid_at = if n > 0 { at as u32 } else { 0 }
            at += 16 * n
            if at + 4 <= end {
                ie.mgmt_group = cipher_of(e[at + 3])
            }
        }
    }
    Some(ie)
}

// ---- the handshakes (IEEE 802.11-2020 §12.7.6, §12.7.7) ---------------------------------------

// An EAPOL-Key frame's fields, by offset from its 802.1X header
// (IEEE 802.1X-2020 §11.3, IEEE 802.11-2020 Figure 12-32).
const O_TYPE: usize = 1        // packet type: 3, EAPOL-Key
const O_LEN: usize = 2         // body length
const O_DESC: usize = 4        // descriptor type: 2, RSN
const O_INFO: usize = 5        // key information
const O_KEYLEN: usize = 7
const O_REPLAY: usize = 9
const O_NONCE: usize = 17
const O_RSC: usize = 65
const O_MIC: usize = 81
const O_DATALEN: usize = 97
const O_DATA: usize = 99

// Key information's bits; version 2: HMAC-SHA1-128 and AES key wrap.
const I_VERSION: u16 = 0x0007
const I_PAIRWISE: u16 = 0x0008
const I_INSTALL: u16 = 0x0040
const I_ACK: u16 = 0x0080
const I_MIC: u16 = 0x0100
const I_SECURE: u16 = 0x0200
const I_ENCRYPTED: u16 = 0x1000

// The largest frame the station sends: message 2 with its RSN element.
pub const OUT_MAX: usize = O_DATA + 22

// rx()'s answer, bits: send the frame in out (out_len bytes, to the AP
// as EtherType 0x888E); install the pairwise key (tk(), at once); install
// the group key (gtk(), gtk_index, rsc); the link is up (the handshake
// is complete). PENDING: message 4 went out and the keys wait for
// txdone(), so that message 4 itself is sent in the clear.
pub const SEND: u8 = 1
pub const PAIRWISE: u8 = 2
pub const GROUP: u8 = 4
pub const DONE: u8 = 8
pub const PENDING: u8 = 16

// Where the station is: before message 1, after message 2 was sent, the
// keys pending until message 4 is out, done (and group rekeys may come).
pub const S_IDLE: u8 = 0
pub const S_MSG2: u8 = 1
pub const S_TXDONE: u8 = 2
pub const S_DONE: u8 = 3

// Why a frame was dropped (the last one, in `drop`): not EAPOL-Key RSN,
// cut short, a replay counter not newer, a MIC that is wrong, key data
// that does not unwrap or holds no GTK, a message out of order.
pub const D_NONE: u8 = 0
pub const D_FORMAT: u8 = 1
pub const D_REPLAY: u8 = 2
pub const D_MIC: u8 = 3
pub const D_KEYDATA: u8 = 4
pub const D_ORDER: u8 = 5

pub struct Sm {
    pub state: u8,
    pub drop: u8,
    pmk: [u8; 32],
    ptk: [u8; 48],         // KCK 0..16, KEK 16..32, TK 32..48
    snonce: [u8; 32],
    anonce: [u8; 32],
    replay: [u8; 8],
    replayed: bool,        // a replay counter has been taken
    aa: [u8; 6],
    spa: [u8; 6],
    pub gtk: [u8; 32],
    pub gtk_len: u8,
    pub gtk_index: u8,
    pub rsc: [u8; 6],
    pub out: [u8; OUT_MAX],
    pub out_len: usize,
}

// A station before new(): no key, no address (a static's first value).
pub const NO_SM: Sm = Sm {
    state: S_IDLE, drop: D_NONE, pmk: [0; 32], ptk: [0; 48], snonce: [0; 32], anonce: [0; 32],
    replay: [0; 8], replayed: false, aa: [0; 6], spa: [0; 6], gtk: [0; 32], gtk_len: 0, gtk_index: 0,
    rsc: [0; 6], out: [0; OUT_MAX], out_len: 0,
}

// A station of address spa on the network whose PMK is pmk.
pub fn new(pmk: [u8; 32], spa: [u8; 6]) -> Sm {
    Sm {
        state: S_IDLE, drop: D_NONE, pmk: pmk, ptk: [0; 48], snonce: [0; 32], anonce: [0; 32],
        replay: [0; 8], replayed: false, aa: [0; 6], spa: spa, gtk: [0; 32], gtk_len: 0, gtk_index: 0,
        rsc: [0; 6], out: [0; OUT_MAX], out_len: 0,
    }
}

// Associated with the AP aa: the handshake starts again, with snonce (32
// random bytes) as the station's nonce.
pub fn begin(sm: &mut Sm, aa: [u8; 6], snonce: [u8; 32]) {
    sm.state = S_IDLE
    sm.drop = D_NONE
    sm.aa = aa
    sm.snonce = snonce
    sm.replayed = false
    sm.gtk_len = 0
}

pub fn in_4way(sm: &Sm) -> bool { sm.state == S_MSG2 || sm.state == S_TXDONE }

// The temporal key, the pairwise CCMP key to install.
pub fn tk(sm: &Sm) -> &[u8] { &sm.ptk[32..48] }

pub fn gtk(sm: &Sm) -> &[u8] { &sm.gtk[0..sm.gtk_len as usize] }

fn be16(b: &[u8], at: usize) -> u16 { (b[at] as u16) << 8 | b[at + 1] as u16 }

// a before b, as the PRF's data orders addresses and nonces
fn lower(a: &[u8], b: &[u8]) -> bool {
    var i: usize = 0
    while i < a.len() {
        if a[i] != b[i] {
            return a[i] < b[i]
        }
        i += 1
    }
    false
}

// PTK = PRF-384(PMK, "Pairwise key expansion", Min(AA,SPA) || Max(AA,SPA)
// || Min(ANonce,SNonce) || Max(ANonce,SNonce)) (§12.7.1.3).
fn derive(sm: &mut Sm) {
    var d: [u8; 76] = [0; 76]
    let a_first = lower(&sm.aa, &sm.spa)
    for i in 0..6 {
        d[i] = if a_first { sm.aa[i] } else { sm.spa[i] }
        d[6 + i] = if a_first { sm.spa[i] } else { sm.aa[i] }
    }
    let n_first = lower(&sm.anonce, &sm.snonce)
    for i in 0..32 {
        d[12 + i] = if n_first { sm.anonce[i] } else { sm.snonce[i] }
        d[44 + i] = if n_first { sm.snonce[i] } else { sm.anonce[i] }
    }
    let label = "Pairwise key expansion"
    prf(&sm.pmk, label, &d, &mut sm.ptk)
}

// The MIC of an EAPOL-Key frame: HMAC-SHA1 under the KCK over the frame
// with its MIC field zero, the first 128 bits.
fn mic_of(sm: &Sm, frame: &[u8]) -> [u8; 16] {
    let zero: [u8; 16] = [0; 16]
    let key = hmac(&sm.ptk[0..16])
    let m = hmac3(&key, &frame[0..O_MIC], &zero, &frame[O_MIC + 16..frame.len()])
    var r: [u8; 16] = [0; 16]
    for i in 0..16 {
        r[i] = m[i]
    }
    r
}

fn mic_ok(sm: &Sm, frame: &[u8]) -> bool {
    let m = mic_of(sm, frame)
    var diff: u8 = 0
    for i in 0..16 {
        diff |= m[i] ^ frame[O_MIC + i]
    }
    diff == 0
}

// The station's frame into out: info, the replay counter echoed, a nonce
// (zero but in message 2), key data; its MIC last.
fn reply(sm: &mut Sm, info: u16, nonce: bool, data: &[u8]) {
    let len = O_DATA + data.len()
    var i: usize = 0
    while i < OUT_MAX {
        sm.out[i] = 0
        i += 1
    }
    sm.out[0] = 2                 // 802.1X-2004
    sm.out[O_TYPE] = 3
    sm.out[O_LEN] = ((len - 4) >> 8) as u8
    sm.out[O_LEN + 1] = (len - 4) as u8
    sm.out[O_DESC] = 2
    sm.out[O_INFO] = (info >> 8) as u8
    sm.out[O_INFO + 1] = info as u8
    for k in 0..8 {
        sm.out[O_REPLAY + k] = sm.replay[k]
    }
    if nonce {
        for k in 0..32 {
            sm.out[O_NONCE + k] = sm.snonce[k]
        }
    }
    sm.out[O_DATALEN] = (data.len() >> 8) as u8
    sm.out[O_DATALEN + 1] = data.len() as u8
    var j: usize = 0
    while j < data.len() {
        sm.out[O_DATA + j] = data[j]
        j += 1
    }
    sm.out_len = len
    let m = mic_of(sm, &sm.out[0..len])
    for k in 0..16 {
        sm.out[O_MIC + k] = m[k]
    }
}

// The GTK KDE of decrypted key data (§12.7.2, Table 12-10: dd, length,
// 00-0F-AC, data type 1, key ID and Tx in a byte, a reserved byte, the
// GTK): false when there is none.
fn take_gtk(sm: &mut Sm, kd: &[u8]) -> bool {
    var at: usize = 0
    while at + 2 <= kd.len() {
        let t = kd[at]
        let l = kd[at + 1] as usize
        if t == 0xDD && l == 0 {
            break   // padding: dd 00 …
        }
        if at + 2 + l > kd.len() {
            return false
        }
        if t == 0xDD && l >= 6 + 16 && kd[at + 2] == 0x00 && kd[at + 3] == 0x0F && kd[at + 4] == 0xAC && kd[at + 5] == 1 {
            let n = l - 6
            if n > 32 {
                return false
            }
            sm.gtk_index = kd[at + 6] & 3
            var i: usize = 0
            while i < n {
                sm.gtk[i] = kd[at + 8 + i]
                i += 1
            }
            sm.gtk_len = n as u8
            return true
        }
        at += 2 + l
    }
    false
}

// Message 3's or a group message's key data, unwrapped under the KEK.
fn key_data(sm: &mut Sm, frame: &[u8], kd: &mut [u8; 256]) -> Option<usize> {
    let n = be16(frame, O_DATALEN) as usize
    if O_DATA + n > frame.len() || n < 24 || n > 256 + 8 || n % 8 != 0 {
        return None
    }
    var kek: [u8; 16] = [0; 16]
    for i in 0..16 {
        kek[i] = sm.ptk[16 + i]
    }
    if !unwrap(&kek, &frame[O_DATA..O_DATA + n], &mut kd[0..n - 8]) {
        return None
    }
    Some(n - 8)
}

fn newer(sm: &Sm, frame: &[u8]) -> bool {
    if !sm.replayed {
        return true
    }
    var i: usize = 0
    while i < 8 {
        let a = frame[O_REPLAY + i]
        if a != sm.replay[i] {
            return a > sm.replay[i]
        }
        i += 1
    }
    false
}

fn take_replay(sm: &mut Sm, frame: &[u8]) {
    for i in 0..8 {
        sm.replay[i] = frame[O_REPLAY + i]
    }
    sm.replayed = true
}

// One EAPOL frame from the AP (from its 802.1X header): what to do, bits
// of SEND, PAIRWISE, GROUP, DONE, PENDING; 0 when it was dropped (why:
// sm.drop).
pub fn rx(sm: &mut Sm, frame: &[u8]) -> u8 {
    sm.drop = D_FORMAT
    if frame.len() < O_DATA || frame[O_TYPE] != 3 || frame[O_DESC] != 2 {
        return 0
    }
    let body = be16(frame, O_LEN) as usize
    if body + 4 > frame.len() || body + 4 < O_DATA {
        return 0
    }
    let f = &frame[0..body + 4]
    let info = be16(f, O_INFO)
    if info & I_VERSION != 2 || info & I_ACK == 0 {
        return 0
    }
    if O_DATA + be16(f, O_DATALEN) as usize > f.len() {
        return 0
    }
    if !newer(sm, f) {
        sm.drop = D_REPLAY
        return 0
    }
    if info & I_PAIRWISE != 0 && info & I_MIC == 0 {
        // message 1: a new ANonce, the PTK, message 2
        for i in 0..32 {
            sm.anonce[i] = f[O_NONCE + i]
        }
        take_replay(sm, f)
        derive(sm)
        reply(sm, 2 | I_PAIRWISE | I_MIC, true, &RSN_IE)
        sm.state = S_MSG2
        sm.drop = D_NONE
        return SEND
    }
    if info & I_PAIRWISE != 0 {
        // message 3: the same ANonce, its MIC, the GTK, message 4
        if sm.state == S_IDLE {
            sm.drop = D_ORDER
            return 0
        }
        var same = true
        for i in 0..32 {
            if f[O_NONCE + i] != sm.anonce[i] {
                same = false
            }
        }
        if !same || info & I_INSTALL == 0 || info & I_ENCRYPTED == 0 {
            sm.drop = D_ORDER
            return 0
        }
        if !mic_ok(sm, f) {
            sm.drop = D_MIC
            return 0
        }
        var kd: [u8; 256] = [0; 256]
        let n = match key_data(sm, f, &mut kd) {
            Some(n) => n,
            None => {
                sm.drop = D_KEYDATA
                return 0
            }
        }
        if !take_gtk(sm, &kd[0..n]) {
            sm.drop = D_KEYDATA
            return 0
        }
        for i in 0..6 {
            sm.rsc[i] = f[O_RSC + i]
        }
        take_replay(sm, f)
        reply(sm, 2 | I_PAIRWISE | I_MIC | I_SECURE, false, &[])
        sm.state = S_TXDONE
        sm.drop = D_NONE
        return SEND | PENDING
    }
    // a group message 1: a new GTK under the PTK, answered at once
    if sm.state != S_DONE {
        sm.drop = D_ORDER
        return 0
    }
    if info & I_MIC == 0 || info & I_ENCRYPTED == 0 {
        return 0
    }
    if !mic_ok(sm, f) {
        sm.drop = D_MIC
        return 0
    }
    var kd2: [u8; 256] = [0; 256]
    let n2 = match key_data(sm, f, &mut kd2) {
        Some(n) => n,
        None => {
            sm.drop = D_KEYDATA
            return 0
        }
    }
    if !take_gtk(sm, &kd2[0..n2]) {
        sm.drop = D_KEYDATA
        return 0
    }
    for i in 0..6 {
        sm.rsc[i] = f[O_RSC + i]
    }
    take_replay(sm, f)
    reply(sm, 2 | I_MIC | I_SECURE, false, &[])
    sm.drop = D_NONE
    SEND | GROUP
}

// Message 4 was sent (ok) or the driver gave up on it: when sent, the
// keys of the handshake are installed and the link is up (PAIRWISE |
// GROUP | DONE); otherwise the AP sends message 3 again.
pub fn txdone(sm: &mut Sm, ok: bool) -> u8 {
    if sm.state != S_TXDONE || !ok {
        return 0
    }
    sm.state = S_DONE
    PAIRWISE | GROUP | DONE
}

// The link went down: a new association begins again with begin().
pub fn reset(sm: &mut Sm) {
    sm.state = S_IDLE
    sm.replayed = false
    sm.gtk_len = 0
}
