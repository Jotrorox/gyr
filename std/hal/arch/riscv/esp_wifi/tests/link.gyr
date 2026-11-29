// The Wi-Fi station's link logic against a mock driver (docs/wifi.md §7):
// the mock records what the station asks of the driver (the frames it
// sends, the element, the association, the keys, the end of the
// handshake) and plays the AP, whose frames are built as std.wpa's own
// handshake test builds them (IEEE 802.11-2020 Figure 12-32, RFC 3394's
// wrap written out, the PTK of the PMK, addresses and nonces worked out
// with Python's hashlib); and the receive ring the driver's callback
// fills and the network device empties.
use hal.arch.riscv.esp_wifi.link
use std.crypto.aes128 as aes
use std.wpa

struct Mock {
    tx: [u8; 200],
    tx_len: usize,
    txs: u32,
    ie: [u8; 32],
    ie_len: usize,
    bssid: [u8; 6],
    connects: u32,
    pairwise: [u8; 16],
    group: [u8; 16],
    group_index: u8,
    group_rsc: u8,
    keys: u32,
    done: u32,
}

fn mock() -> Mock {
    Mock { tx: [0; 200], tx_len: 0, txs: 0, ie: [0; 32], ie_len: 0, bssid: [0; 6], connects: 0, pairwise: [0; 16], group: [0; 16], group_index: 0, group_rsc: 0, keys: 0, done: 0 }
}

fn tx(m: &mut Mock, frame: &[u8]) -> bool {
    var i: usize = 0
    while i < frame.len() && i < 200 {
        m.tx[i] = frame[i]
        i += 1
    }
    m.tx_len = i
    m.txs += 1
    true
}

fn set_ie(m: &mut Mock, ie: &[u8]) -> i32 {
    var i: usize = 0
    while i < ie.len() && i < 32 {
        m.ie[i] = ie[i]
        i += 1
    }
    m.ie_len = i
    0
}

fn connect(m: &mut Mock, bssid: &[u8]) -> i32 {
    for i in 0..6 {
        m.bssid[i] = bssid[i]
    }
    m.connects += 1
    0
}

fn set_key(m: &mut Mock, group: bool, index: u8, rsc: &[u8], key: &[u8]) -> i32 {
    for i in 0..16 {
        if group {
            m.group[i] = key[i]
        } else {
            m.pairwise[i] = key[i]
        }
    }
    if group {
        m.group_index = index
        m.group_rsc = rsc[0]
    }
    m.keys += 1
    0
}

fn auth_done(m: &mut Mock) { m.done += 1 }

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

fn eap(m: &Mock) -> &[u8] { &m.tx[14..m.tx_len] }

#[test]
fn join_wpa2() {
    var m = mock()
    var st = link.station(SPA, PMK, true)
    link.event(&mut st, link.EV_STA_START, &[])
    assert(st.state == link.STARTED)
    // the driver picked the AP: the element, then the association
    assert(link.connect(&mut st, &mut m, &AA, nonce(0x40)) == 0)
    assert(st.state == link.JOINING && m.connects == 1 && same(&m.bssid, &AA))
    assert(same(&m.ie[0..m.ie_len], &wpa.RSN_IE))
    // message 1 from the AP: message 2 goes out as an Ethernet frame to
    // the AP from the station, EtherType 0x888E
    let m1 = frame(0x008A, 1, &nonce(0x10), 0, &[])
    assert(link.eapol(&mut st, &mut m, &AA, &m1.b[0..m1.len]) == 0)
    assert(m.txs == 1 && same(&m.tx[0..6], &AA) && same(&m.tx[6..12], &SPA))
    assert(m.tx[12] == 0x88 && m.tx[13] == 0x8E && m.tx_len == 14 + 121)
    assert(mic_ok(eap(&m)) && link.in_4way(&st))
    // message 3: message 4, and no key before it is out
    var kd: [u8; 64] = [0; 64]
    let n = keydata(&GTK1, true, &mut kd)
    let m3 = frame(0x13CA, 2, &nonce(0x10), 5, &kd[0..n])
    assert(link.eapol(&mut st, &mut m, &AA, &m3.b[0..m3.len]) == 0)
    assert(m.txs == 2 && m.tx_len == 14 + 99 && mic_ok(eap(&m)) && m.keys == 0)
    link.txdone(&mut st, &mut m, true)
    assert(m.keys == 2 && m.done == 1)
    assert(same(&m.pairwise, &TK) && same(&m.group, &GTK1) && m.group_index == 1 && m.group_rsc == 5)
    // the driver says connected
    link.event(&mut st, link.EV_STA_CONNECTED, &[])
    assert(st.state == link.UP && !link.in_4way(&st))
}

#[test]
fn refused_frames() {
    var m = mock()
    var st = link.station(SPA, PMK, true)
    assert(link.connect(&mut st, &mut m, &AA, nonce(0x40)) == 0)
    let m1 = frame(0x008A, 1, &nonce(0x10), 0, &[])
    // from another station: not the AP's
    let other: [u8; 6] = [0x00, 0x11, 0x22, 0x33, 0x44, 0x56]
    assert(link.eapol(&mut st, &mut m, &other, &m1.b[0..m1.len]) == -1 && m.txs == 0)
    // a frame std.wpa drops sends nothing
    let short: [u8; 4] = [2, 3, 0, 0]
    assert(link.eapol(&mut st, &mut m, &AA, &short) == 0 && m.txs == 0)
    // a bssid that is not an address
    assert(link.connect(&mut st, &mut m, &AA[0..5], nonce(0x40)) == -1)
}

#[test]
fn open_network() {
    var m = mock()
    var st = link.station(SPA, [0; 32], false)
    assert(link.connect(&mut st, &mut m, &AA, nonce(0x40)) == 0)
    assert(m.ie_len == 0 && m.connects == 1)
    let m1 = frame(0x008A, 1, &nonce(0x10), 0, &[])
    assert(link.eapol(&mut st, &mut m, &AA, &m1.b[0..m1.len]) == -1 && m.txs == 0)
}

#[test]
fn disconnected() {
    var m = mock()
    var st = link.station(SPA, PMK, true)
    assert(link.connect(&mut st, &mut m, &AA, nonce(0x40)) == 0)
    let m1 = frame(0x008A, 1, &nonce(0x10), 0, &[])
    assert(link.eapol(&mut st, &mut m, &AA, &m1.b[0..m1.len]) == 0)
    // wifi_event_sta_disconnected_t: reason 15, WIFI_REASON_4WAY_HANDSHAKE_TIMEOUT
    var d: [u8; 41] = [0; 41]
    d[39] = 15
    link.event(&mut st, link.EV_STA_DISCONNECTED, &d)
    assert(st.state == link.FAILED && st.reason == 15 && !link.in_4way(&st))
}

#[test]
fn ring_order_and_drops() {
    var r = link.ring<64>()
    var out: [u8; ..1514] = []
    assert(!link.take(&mut r, &mut out))
    let a: [u8; 20] = [1; 20]
    let b: [u8; 30] = [2; 30]
    assert(link.put(&mut r, &a) && link.put(&mut r, &b))
    // 22 + 32 bytes used: another 20-byte frame does not fit
    assert(!link.put(&mut r, &a) && r.dropped == 1)
    assert(link.take(&mut r, &mut out) && out.len() == 20 && out[19] == 1)
    // room again, the ring wrapping round its end
    let c: [u8; 18] = [3; 18]
    assert(link.put(&mut r, &c))
    assert(link.take(&mut r, &mut out) && out.len() == 30 && out[0] == 2)
    assert(link.take(&mut r, &mut out) && out.len() == 18 && out[17] == 3)
    assert(!link.take(&mut r, &mut out) && r.frames == 0)
    // longer than an Ethernet frame
    var big = link.ring<2048>()
    let huge: [u8; 1515] = [0; 1515]
    assert(!link.put(&mut big, &huge) && big.dropped == 1)
}
