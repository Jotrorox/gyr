// The Wi-Fi station's link logic (docs/wifi.md §4, §5): what the ESP32-C3
// binding (hal.arch.riscv.esp_wifi) does with what the driver hands it,
// written against a Driver trait so that the same code runs over the blob
// and over a mock driver under `mote test` (tests/).
//
// - The receive ring: the driver's receive callback copies each Ethernet
//   frame in (put), on the driver's thread; the network device's recv
//   takes them out in order (take). A frame the ring has no room for is
//   dropped and counted, as a full NIC drops one.
// - The station: the supplicant (std.wpa) between the driver's
//   association and its EAPOL frames. connect() sets the RSN element and
//   asks the driver to associate; eapol() hands a frame to std.wpa and
//   does what it answers through the Driver: send the reply, install the
//   keys once message 4 is out (txdone()), tell the driver the link is
//   authenticated; event() follows the driver's events (connected,
//   disconnected and why).
//
// The functions that call the Driver are #[recursive(max_depth = 2)]: a
// driver's C code may call the program's callbacks, which are what calls
// them (docs/wifi.md §6.2); the binding's callbacks and entry points say
// the same.

use std.wpa

// What the station needs of the Wi-Fi driver.
pub trait Driver {
    // an Ethernet frame (destination, source, EtherType, payload) to send
    fn tx(&mut self, frame: &[u8]) -> bool
    // the RSN element of the association request
    fn set_ie(&mut self, ie: &[u8]) -> i32
    // associate with bssid now (its element set)
    fn connect(&mut self, bssid: &[u8]) -> i32
    // install a CCMP key: the pairwise one (group false, index 0) or the
    // group key of index `index`, with its receive sequence counter
    fn set_key(&mut self, group: bool, index: u8, rsc: &[u8], key: &[u8]) -> i32
    // the 4-way handshake is complete: data may flow
    fn auth_done(&mut self)
}

// ---- the receive ring ----------------------------------------------------------------

// Frames back to back in n bytes, each behind its length (two bytes).
pub struct Ring<n: usize> {
    pub buf: [u8; n],
    pub head: usize,
    pub len: usize,
    pub frames: u16,
    pub dropped: u32,
}

pub fn ring<n: usize>() -> Ring<n> { Ring { buf: [0; n], head: 0, len: 0, frames: 0, dropped: 0 } }

fn at<n: usize>(r: &Ring<n>, k: usize) -> usize { (r.head + k) % n }

// A frame in, when it fits (at most 1514 bytes); false: dropped.
pub fn put<n: usize>(r: &mut Ring<n>, frame: &[u8]) -> bool {
    if frame.len() > 1514 || r.len + 2 + frame.len() > n {
        r.dropped +%= 1
        return false
    }
    let w = at(r, r.len)
    r.buf[w] = (frame.len() >> 8) as u8
    r.buf[(w + 1) % n] = frame.len() as u8
    var i: usize = 0
    while i < frame.len() {
        r.buf[(w + 2 + i) % n] = frame[i]
        i += 1
    }
    r.len += 2 + frame.len()
    r.frames += 1
    true
}

// The oldest frame into out (cleared first): false when there is none.
pub fn take<n: usize>(r: &mut Ring<n>, out: &mut [u8; ..1514]) -> bool {
    out.clear()
    if r.frames == 0 {
        return false
    }
    let len = (r.buf[r.head] as usize) << 8 | r.buf[at(r, 1)] as usize
    var i: usize = 0
    while i < len {
        out.push(r.buf[at(r, 2 + i)])
        i += 1
    }
    r.head = at(r, 2 + len)
    r.len -= 2 + len
    r.frames -= 1
    true
}

// ---- the station -------------------------------------------------------------------------

// The driver's events (ESP-IDF's wifi_event_t), and the fields of
// WIFI_EVENT_STA_DISCONNECTED's data (wifi_event_sta_disconnected_t:
// ssid[32], ssid_len, bssid[6], reason, rssi).
pub const EV_STA_START: i32 = 2
pub const EV_STA_STOP: i32 = 3
pub const EV_STA_CONNECTED: i32 = 4
pub const EV_STA_DISCONNECTED: i32 = 5
const DISC_REASON: usize = 39

// Where the station is.
pub const DOWN: u8 = 0        // not started, or stopped
pub const STARTED: u8 = 1     // the driver runs, not associated
pub const JOINING: u8 = 2     // associating, or in the 4-way handshake
pub const UP: u8 = 3          // associated and authenticated
pub const FAILED: u8 = 4      // the last attempt failed: `reason` says why

pub struct Station {
    pub state: u8,
    pub reason: u8,           // wifi_err_reason_t of the last disconnection
    pub secure: bool,         // WPA2-PSK; false: an open network
    pub mac: [u8; 6],
    pub bssid: [u8; 6],
    pub sm: wpa.Sm,
    pub sent: u32,            // EAPOL frames sent
    eth: [u8; 14 + wpa.OUT_MAX],
}

// A station before station() (a static's first value).
pub const NO_STATION: Station = Station { state: DOWN, reason: 0, secure: false, mac: [0; 6], bssid: [0; 6], sm: wpa.NO_SM, sent: 0, eth: [0; 14 + wpa.OUT_MAX] }

// A station of address mac; pmk is the network's (wpa.pmk), all zero
// for an open network.
pub fn station(mac: [u8; 6], pmk: [u8; 32], secure: bool) -> Station {
    Station { state: DOWN, reason: 0, secure: secure, mac: mac, bssid: [0; 6], sm: wpa.new(pmk, mac), sent: 0, eth: [0; 14 + wpa.OUT_MAX] }
}

// The driver chose bssid and asks the supplicant to associate
// (wpa_sta_connect): the element, the handshake's start, the association.
#[recursive(max_depth = 2)]
pub fn connect<D: Driver>(st: &mut Station, d: &mut D, bssid: &[u8], snonce: [u8; 32]) -> i32 {
    if bssid.len() != 6 {
        return -1
    }
    for i in 0..6 {
        st.bssid[i] = bssid[i]
    }
    st.state = JOINING
    if st.secure {
        let r = d.set_ie(&wpa.RSN_IE)
        if r != 0 {
            return r
        }
        wpa.begin(&mut st.sm, st.bssid, snonce)
    }
    d.connect(bssid)
}

#[recursive(max_depth = 2)]
fn act<D: Driver>(st: &mut Station, d: &mut D, what: u8) {
    if what & wpa.SEND != 0 {
        for i in 0..6 {
            st.eth[i] = st.bssid[i]
            st.eth[6 + i] = st.mac[i]
        }
        st.eth[12] = 0x88   // EtherType 0x888E: EAPOL
        st.eth[13] = 0x8E
        var i: usize = 0
        while i < st.sm.out_len {
            st.eth[14 + i] = st.sm.out[i]
            i += 1
        }
        if d.tx(&st.eth[0..14 + st.sm.out_len]) {
            st.sent +%= 1
        }
    }
    if what & wpa.PAIRWISE != 0 {
        let zero: [u8; 6] = [0; 6]
        let _ = d.set_key(false, 0, &zero, wpa.tk(&st.sm))
    }
    if what & wpa.GROUP != 0 {
        let _ = d.set_key(true, st.sm.gtk_index, &st.sm.rsc, wpa.gtk(&st.sm))
    }
    if what & wpa.DONE != 0 {
        d.auth_done()
    }
}

// An EAPOL frame from src (wpa_sta_rx_eapol), from its 802.1X header.
#[recursive(max_depth = 2)]
pub fn eapol<D: Driver>(st: &mut Station, d: &mut D, src: &[u8], frame: &[u8]) -> i32 {
    if !st.secure || src.len() != 6 {
        return -1
    }
    var from_ap = true
    for i in 0..6 {
        if src[i] != st.bssid[i] {
            from_ap = false
        }
    }
    if !from_ap {
        return -1
    }
    act(st, d, wpa.rx(&mut st.sm, frame))
    0
}

// The driver sent an EAPOL frame (ok) or gave up on it.
#[recursive(max_depth = 2)]
pub fn txdone<D: Driver>(st: &mut Station, d: &mut D, ok: bool) {
    act(st, d, wpa.txdone(&mut st.sm, ok))
}

// One of the driver's events, with its data.
pub fn event(st: &mut Station, id: i32, data: &[u8]) {
    if id == EV_STA_START {
        st.state = STARTED
    } else if id == EV_STA_STOP {
        st.state = DOWN
    } else if id == EV_STA_CONNECTED {
        st.state = UP
    } else if id == EV_STA_DISCONNECTED {
        st.reason = if data.len() > DISC_REASON { data[DISC_REASON] } else { 0 }
        st.state = FAILED
        wpa.reset(&mut st.sm)
    }
}

pub fn in_4way(st: &Station) -> bool { wpa.in_4way(&st.sm) }
