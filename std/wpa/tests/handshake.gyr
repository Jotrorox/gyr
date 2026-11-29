// std.wpa's 4-way and group key handshakes against a mock AP
// (docs/wifi.md §5.4). The AP is this file: it builds each EAPOL-Key frame
// from IEEE 802.11-2020 Figure 12-32's layout, MICs it under the KCK with
// the HMAC-SHA1 the vectors test, and wraps its key data with AES key
// wrap written here from RFC 3394 §2.2.1 (the station unwraps with its
// own §2.2.2). The PMK is J.4.2's ("password", "IEEE"); the PTK the
// station must derive from it, the AP's address 00:11:22:33:44:55, the
// station's 02:00:00:00:00:02, ANonce 0x10..0x2f and SNonce 0x40..0x5f is
// worked out from §12.7.1.3's definition with Python's hashlib and hmac
// (KCK, KEK and TK below), not by this module.
use std.crypto.aes128 as aes
use std.wpa

const PMK: [u8; 32] = [
    0xf4, 0x2c, 0x6f, 0xc5, 0x2d, 0xf0, 0xeb, 0xef, 0x9e, 0xbb, 0x4b, 0x90, 0xb3, 0x8a, 0x5f, 0x90,
    0x2e, 0x83, 0xfe, 0x1b, 0x13, 0x5a, 0x70, 0xe2, 0x3a, 0xed, 0x76, 0x2e, 0x97, 0x10, 0xa1, 0x2e,
]
const KCK: [u8; 16] = [0x73, 0xda, 0xc1, 0xbe, 0xb3, 0x14, 0xaf, 0x5e, 0x7b, 0x8e, 0x85, 0xce, 0x3d, 0x8f, 0xfc, 0x12]
const KEK: [u8; 16] = [0x92, 0x77, 0x80, 0x2d, 0x5b, 0x3b, 0x61, 0xf0, 0xec, 0x9c, 0x68, 0xf1, 0xe5, 0xc6, 0xaf, 0x2d]
const TK: [u8; 16] = [0x3a, 0x44, 0xba, 0xb8, 0x3b, 0xad, 0xc4, 0x26, 0x7c, 0x95, 0x89, 0xc5, 0xbd, 0x61, 0x08, 0x81]
const AA: [u8; 6] = [0x00, 0x11, 0x22, 0x33, 0x44, 0x55]
const SPA: [u8; 6] = [0x02, 0x00, 0x00, 0x00, 0x00, 0x02]
const GTK1: [u8; 16] = [0xA0, 0xA1, 0xA2, 0xA3, 0xA4, 0xA5, 0xA6, 0xA7, 0xA8, 0xA9, 0xAA, 0xAB, 0xAC, 0xAD, 0xAE, 0xAF]
const GTK2: [u8; 16] = [0xB0, 0xB1, 0xB2, 0xB3, 0xB4, 0xB5, 0xB6, 0xB7, 0xB8, 0xB9, 0xBA, 0xBB, 0xBC, 0xBD, 0xBE, 0xBF]

fn nonce(first: u8) -> [u8; 32] {
    var n: [u8; 32] = [0; 32]
    for i in 0..32 {
        n[i] = first + i as u8
    }
    n
}

fn same(a: &[u8], b: &[u8]) -> bool {
    if a.len() != b.len() {
        return false
    }
    var i: usize = 0
    while i < a.len() {
        if a[i] != b[i] {
            return false
        }
        i += 1
    }
    true
}

// RFC 3394 §2.2.1: n 64-bit blocks of p under the KEK, into c (n + 1).
fn wrap(p: &[u8], c: &mut [u8]) {
    let n = p.len() / 8
    let k = aes.new(&KEK)
    var a: [u8; 8] = [0xA6; 8]
    var r: [u8; 64] = [0; 64]
    for i in 0..n * 8 {
        r[i] = p[i]
    }
    for j in 0..6 {
        for i in 1..n + 1 {
            var b: [u8; 16] = [0; 16]
            for x in 0..8 {
                b[x] = a[x]
                b[8 + x] = r[(i - 1) * 8 + x]
            }
            aes.encrypt_block(&k, &mut b)
            let t = (n * j + i) as u32
            for x in 0..8 {
                a[x] = b[x]
                r[(i - 1) * 8 + x] = b[8 + x]
            }
            a[7] = a[7] ^ t as u8
            a[6] = a[6] ^ (t >> 8) as u8
        }
    }
    for x in 0..8 {
        c[x] = a[x]
    }
    for i in 0..n * 8 {
        c[8 + i] = r[i]
    }
}

// An EAPOL-Key frame from the AP: info, replay counter, nonce, RSC, key
// data, its MIC under the KCK when info asks for one.
struct Frame {
    b: [u8; 200],
    len: usize,
}

fn frame(info: u16, replay: u8, n: &[u8; 32], rsc: u8, data: &[u8]) -> Frame {
    var f = Frame { b: [0; 200], len: 99 + data.len() }
    f.b[0] = 2
    f.b[1] = 3
    f.b[2] = ((f.len - 4) >> 8) as u8
    f.b[3] = (f.len - 4) as u8
    f.b[4] = 2
    f.b[5] = (info >> 8) as u8
    f.b[6] = info as u8
    f.b[8] = 16                 // key length: CCMP
    f.b[16] = replay
    for i in 0..32 {
        f.b[17 + i] = n[i]
    }
    f.b[65] = rsc
    f.b[97] = (data.len() >> 8) as u8
    f.b[98] = data.len() as u8
    var i: usize = 0
    while i < data.len() {
        f.b[99 + i] = data[i]
        i += 1
    }
    if info & 0x0100 != 0 {
        let m = mic(&f.b[0..f.len])
        for k in 0..16 {
            f.b[81 + k] = m[k]
        }
    }
    f
}

fn mic(b: &[u8]) -> [u8; 20] {
    let zero: [u8; 16] = [0; 16]
    wpa.hmac3(&wpa.hmac(&KCK), &b[0..81], &zero, &b[97..b.len()])
}

fn mic_ok(b: &[u8]) -> bool {
    let m = mic(b)
    same(&m[0..16], &b[81..97])
}

// Message 3's or a group message's key data, wrapped: the AP's RSN
// element (in message 3), the GTK KDE (key ID 1), padding to 8 bytes.
fn keydata(gtk: &[u8; 16], with_ie: bool, out: &mut [u8; 64]) -> usize {
    var p: [u8; 56] = [0; 56]
    var n: usize = 0
    if with_ie {
        for i in 0..22 {
            p[i] = wpa.RSN_IE[i]
        }
        n = 22
    }
    let kde: [u8; 8] = [0xDD, 22, 0x00, 0x0F, 0xAC, 1, 1, 0]
    for i in 0..8 {
        p[n + i] = kde[i]
    }
    for i in 0..16 {
        p[n + 8 + i] = gtk[i]
    }
    n += 24
    if n % 8 != 0 {
        p[n] = 0xDD   // padding: dd, then zeros
        n = (n + 7) / 8 * 8
    }
    wrap(&p[0..n], &mut out[0..n + 8])
    n + 8
}

fn station() -> wpa.Sm {
    var sm = wpa.new(PMK, SPA)
    wpa.begin(&mut sm, AA, nonce(0x40))
    sm
}

fn info_of(sm: &wpa.Sm) -> u16 { (sm.out[5] as u16) << 8 | sm.out[6] as u16 }

#[test]
fn four_way() {
    var sm = station()
    // message 1: pairwise, ack, version 2
    let m1 = frame(0x008A, 1, &nonce(0x10), 0, &[])
    assert(wpa.rx(&mut sm, &m1.b[0..m1.len]) == wpa.SEND)
    assert(wpa.in_4way(&sm))
    // message 2: pairwise, MIC, version 2; replay 1; the SNonce; the RSN
    // element as key data; a MIC under the KCK the PTK gives
    let m2 = &sm.out[0..sm.out_len]
    assert(sm.out_len == 99 + 22)
    assert(info_of(&sm) == 0x010A && m2[16] == 1 && m2[4] == 2 && m2[1] == 3)
    assert(same(&m2[17..49], &nonce(0x40)))
    assert(m2[98] == 22 && same(&m2[99..121], &wpa.RSN_IE))
    assert(mic_ok(m2))
    // message 3: install, ack, MIC, secure, encrypted; replay 2; RSC 5
    var kd: [u8; 64] = [0; 64]
    let n = keydata(&GTK1, true, &mut kd)
    let m3 = frame(0x13CA, 2, &nonce(0x10), 5, &kd[0..n])
    assert(wpa.rx(&mut sm, &m3.b[0..m3.len]) == wpa.SEND | wpa.PENDING)
    // message 4: MIC, secure; replay 2; no nonce, no key data
    let m4 = &sm.out[0..sm.out_len]
    assert(sm.out_len == 99 && info_of(&sm) == 0x030A && m4[16] == 2)
    let zero: [u8; 32] = [0; 32]
    assert(same(&m4[17..49], &zero) && mic_ok(m4))
    // the keys only once message 4 is out
    assert(wpa.txdone(&mut sm, false) == 0)
    assert(wpa.txdone(&mut sm, true) == wpa.PAIRWISE | wpa.GROUP | wpa.DONE)
    assert(!wpa.in_4way(&sm) && sm.state == wpa.S_DONE)
    assert(same(wpa.tk(&sm), &TK))
    assert(same(wpa.gtk(&sm), &GTK1) && sm.gtk_index == 1 && sm.rsc[0] == 5)
}

#[test]
fn dropped() {
    var sm = station()
    // message 3 before message 1
    var kd: [u8; 64] = [0; 64]
    let n = keydata(&GTK1, true, &mut kd)
    let early = frame(0x13CA, 2, &nonce(0x10), 0, &kd[0..n])
    assert(wpa.rx(&mut sm, &early.b[0..early.len]) == 0 && sm.drop == wpa.D_ORDER)
    let m1 = frame(0x008A, 1, &nonce(0x10), 0, &[])
    assert(wpa.rx(&mut sm, &m1.b[0..m1.len]) == wpa.SEND)
    // the same replay counter again
    assert(wpa.rx(&mut sm, &m1.b[0..m1.len]) == 0 && sm.drop == wpa.D_REPLAY)
    // a MIC one bit off
    var bad = frame(0x13CA, 3, &nonce(0x10), 0, &kd[0..n])
    bad.b[90] = bad.b[90] ^ 0x01
    assert(wpa.rx(&mut sm, &bad.b[0..bad.len]) == 0 && sm.drop == wpa.D_MIC)
    // another ANonce in message 3
    let other = frame(0x13CA, 3, &nonce(0x11), 0, &kd[0..n])
    assert(wpa.rx(&mut sm, &other.b[0..other.len]) == 0 && sm.drop == wpa.D_ORDER)
    // key data the KEK does not unwrap
    var kd2 = kd
    kd2[3] = kd2[3] ^ 0x80
    let broken = frame(0x13CA, 3, &nonce(0x10), 0, &kd2[0..n])
    assert(wpa.rx(&mut sm, &broken.b[0..broken.len]) == 0 && sm.drop == wpa.D_KEYDATA)
    // not EAPOL-Key, and cut short
    let short: [u8; 10] = [2, 3, 0, 95, 2, 0, 0x8A, 0, 16, 0]
    assert(wpa.rx(&mut sm, &short) == 0 && sm.drop == wpa.D_FORMAT)
    // the good message 3 still completes it
    let m3 = frame(0x13CA, 3, &nonce(0x10), 0, &kd[0..n])
    assert(wpa.rx(&mut sm, &m3.b[0..m3.len]) == wpa.SEND | wpa.PENDING)
}

#[test]
fn group_rekey() {
    var sm = station()
    // a group message before the 4-way handshake is done: dropped
    var kd: [u8; 64] = [0; 64]
    let ng = keydata(&GTK2, false, &mut kd)
    let g0 = frame(0x1382, 1, &[0; 32], 0, &kd[0..ng])
    assert(wpa.rx(&mut sm, &g0.b[0..g0.len]) == 0 && sm.drop == wpa.D_ORDER)
    let m1 = frame(0x008A, 2, &nonce(0x10), 0, &[])
    assert(wpa.rx(&mut sm, &m1.b[0..m1.len]) == wpa.SEND)
    var k3: [u8; 64] = [0; 64]
    let n3 = keydata(&GTK1, true, &mut k3)
    let m3 = frame(0x13CA, 3, &nonce(0x10), 0, &k3[0..n3])
    assert(wpa.rx(&mut sm, &m3.b[0..m3.len]) == wpa.SEND | wpa.PENDING)
    assert(wpa.txdone(&mut sm, true) == wpa.PAIRWISE | wpa.GROUP | wpa.DONE)
    // group message 1: ack, MIC, secure, encrypted; a new GTK at once,
    // and message 2: MIC, secure, the replay counter echoed
    let g1 = frame(0x1382, 4, &[0; 32], 9, &kd[0..ng])
    assert(wpa.rx(&mut sm, &g1.b[0..g1.len]) == wpa.SEND | wpa.GROUP)
    assert(info_of(&sm) == 0x0302 && sm.out[16] == 4 && mic_ok(&sm.out[0..sm.out_len]))
    assert(same(wpa.gtk(&sm), &GTK2) && sm.rsc[0] == 9)
    // the link drops: a new association starts over
    wpa.reset(&mut sm)
    assert(sm.state == wpa.S_IDLE && wpa.gtk(&sm).len() == 0)
}
