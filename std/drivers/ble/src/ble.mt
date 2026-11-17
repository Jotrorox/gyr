// A BLE advertiser (docs/blob_osi.md §7): legacy advertising, the kind
// every phone's scanner lists, over any controller that speaks HCI
// (hal.traits.Hci). The commands and events are the Core Specification's
// (5.4, Vol 4, Part E, §7.3.2 HCI_Reset, §7.8.5 LE Set Advertising
// Parameters, §7.8.7 LE Set Advertising Data, §7.8.9 LE Set Advertising
// Enable; §7.7.14 Command Complete, §7.7.15 Command Status), the
// advertising data's structures the Supplement's (CSS v11, Part A: Flags,
// Complete Local Name, Manufacturer Specific Data).
//
//     let hci = esp_ble.start(&mut cfg)?          // the ESP32-C3's controller
//     var adv = await ble.advertiser(hci)?
//     await adv.advertise(b"mote-temp", &frame, 1.s())?
//     await adv.update(&next)?                    // new data, still advertising
//
// or in doc.pdf's form, the name first and the payload as it comes:
//
//     var adv = await ble.init(hci, b"mote-temp")?
//     await adv.set_payload(&frame)?              // starts advertising
//     await adv.set_payload(&next)?               // new data
//
// The encoders are plain functions, so the bytes are tested without a
// controller (tests/hci.mt).

use hal.traits.Hci

pub enum Error {
    Status(u8),    // the controller refused a command: its HCI error code
    BadEvent,      // an event that does not answer the command sent
    TooLong,       // the name and the payload do not fit in 31 bytes
    Interval,      // an interval outside 20 ms .. 10.24 s
}

// H4 packet types, and the commands' opcodes (OGF << 10 | OCF).
pub const H4_CMD: u8 = 0x01
pub const H4_EVENT: u8 = 0x04
pub const OP_RESET: u16 = 0x0C03
pub const OP_ADV_PARAMS: u16 = 0x2006
pub const OP_ADV_DATA: u16 = 0x2008
pub const OP_ADV_ENABLE: u16 = 0x200A

// The advertising data's limit (a legacy PDU's AdvData), the AD types
// used, and the company identifier for tests and prototypes that the
// Bluetooth SIG keeps unassigned (0xFFFF).
pub const AD_MAX: usize = 31
pub const AD_FLAGS: u8 = 0x01
pub const AD_NAME: u8 = 0x09
pub const AD_MANUFACTURER: u8 = 0xFF
pub const COMPANY_TEST: u16 = 0xFFFF

// The longest command sent (LE Set Advertising Data): every encoder
// writes into a buffer of this size.
pub const CMD_MAX: usize = 36

// ---- encoders --------------------------------------------------------------

fn header(out: &mut [u8; 36], op: u16, len: u8) {
    out[0] = H4_CMD
    out[1] = op as u8
    out[2] = (op >> 8) as u8
    out[3] = len
}

// HCI_Reset into out: its length.
pub fn cmd_reset(out: &mut [u8; 36]) -> usize {
    header(out, OP_RESET, 0)
    4
}

// An interval in 0.625 ms units, or Interval: 20 ms .. 10.24 s (0x0020 ..
// 0x4000), the range of both kinds of advertising used here.
pub fn interval_units(d: Duration) -> Result<u16, Error> {
    let us = d / 1.us()
    if us < 20_000 || us > 10_240_000 {
        return Err(Error.Interval)
    }
    Ok((us * 8 / 5000) as u16)
}

// LE Set Advertising Parameters: undirected advertising every `units`,
// connectable (ADV_IND) or not (ADV_NONCONN_IND), from the public
// address, on all three channels, no filter.
pub fn cmd_adv_params(units: u16, connectable: bool, out: &mut [u8; 36]) -> usize {
    header(out, OP_ADV_PARAMS, 15)
    out[4] = units as u8
    out[5] = (units >> 8) as u8
    out[6] = units as u8
    out[7] = (units >> 8) as u8
    out[8] = if connectable { 0x00 } else { 0x03 }
    var i: usize = 9
    while i < 17 {
        out[i] = 0      // own address public, peer address type and address unused
        i += 1
    }
    out[17] = 0x07      // channels 37, 38, 39
    out[18] = 0x00      // no filter
    19
}

// LE Set Advertising Data: ad's bytes, the rest of the 31 zero.
pub fn cmd_adv_data(ad: &[u8], out: &mut [u8; 36]) -> usize {
    header(out, OP_ADV_DATA, 32)
    out[4] = ad.len() as u8
    var i: usize = 0
    while i < AD_MAX {
        out[5 + i] = if i < ad.len() { ad[i] } else { 0 }
        i += 1
    }
    36
}

// LE Set Advertising Enable.
pub fn cmd_adv_enable(on: bool, out: &mut [u8; 36]) -> usize {
    header(out, OP_ADV_ENABLE, 1)
    out[4] = if on { 1 } else { 0 }
    5
}

// The advertising data: Flags (LE General Discoverable, BR/EDR not
// supported), the Complete Local Name, and the payload as Manufacturer
// Specific Data under company (left out when the payload is empty), the
// rest of the 31 bytes zero. Its length, or TooLong (and out as it was).
pub fn ad_data(name: &[u8], company: u16, payload: &[u8], out: &mut [u8; 31]) -> Result<usize, Error> {
    let n = name.len()
    let p = payload.len()
    // Flags 3, the name 2 + n, the payload 4 + p when there is one (one
    // test after another, so each bounds what the next adds)
    if n > AD_MAX - 5 {
        return Err(Error.TooLong)
    }
    if p > AD_MAX - 9 {
        return Err(Error.TooLong)
    }
    if p > 0 {
        if n + p > AD_MAX - 9 {
            return Err(Error.TooLong)
        }
    }
    out[0] = 2
    out[1] = AD_FLAGS
    out[2] = 0x06
    out[3] = (n + 1) as u8
    out[4] = AD_NAME
    var i: usize = 0
    while i < n {
        out[5 + i] = name[i]
        i += 1
    }
    ad_payload(company, payload, out)
}

// The payload's structure after the name already in out (ad_data's
// layout), in place, the rest of the 31 bytes zero (the AdvData's
// non-significant part, Core 5.4 Vol 3 Part C §11): the data's length, or
// TooLong (and out as it was).
pub fn ad_payload(company: u16, payload: &[u8], out: &mut [u8; 31]) -> Result<usize, Error> {
    let p = payload.len()
    var at = out[3] as usize + 4
    if p > 0 {
        if at > AD_MAX - 5 {
            return Err(Error.TooLong)
        }
        if p > AD_MAX - 4 - at {
            return Err(Error.TooLong)
        }
        out[at] = (p + 3) as u8
        out[at + 1] = AD_MANUFACTURER
        out[at + 2] = company as u8
        out[at + 3] = (company >> 8) as u8
        at += 4
    }
    let end = at + p
    var i: usize = 0
    while at < AD_MAX {
        if i < p {
            out[at] = payload[i]
        } else {
            out[at] = 0
        }
        at += 1
        i +%= 1      // at most 31 turns
    }
    Ok(end)
}

// What event ev[..n] says about command op: Some(status) for its Command
// Complete (the first return parameter) or Command Status; None for any
// other event.
pub fn answer(ev: &[u8; 64], n: usize, op: u16) -> Option<u8> {
    if n < 7 || ev[0] != H4_EVENT || ev[2] < 4 || n < 3 + ev[2] as usize {
        return None
    }
    if ev[1] == 0x0E && (ev[4] as u16 | (ev[5] as u16) << 8) == op {
        return Some(ev[6])
    }
    if ev[1] == 0x0F && (ev[5] as u16 | (ev[6] as u16) << 8) == op {
        return Some(ev[3])
    }
    None
}

// ---- the Advertiser ------------------------------------------------------------

// An advertiser on controller hci, its data, its interval, and whether it
// is on.
pub struct Advertiser<H: Hci> {
    pub hci: H,        // the controller's transport
    ad: [u8; 31],
    ad_len: u8,
    units: u16,
    pub on: bool,
}

// The steps every exchange with the controller is a run of: HCI_Reset,
// advertising off, the parameters, the data, advertising on.
const S_RESET: u8 = 0
const S_OFF: u8 = 1
const S_PARAMS: u8 = 2
const S_DATA: u8 = 3
const S_ON: u8 = 4

// The interval set_payload starts advertising at, 1 s in 0.625 ms units.
pub const INTERVAL_UNITS: u16 = 1600

// The steps' commands as the encoders above make them, 19 bytes each (a
// command's length is its byte 3 plus 4): HCI_Reset, advertising off, the
// parameters (not connectable, the interval patched in at 4..8), the
// data's header (the data follows), advertising on.
const STEPS: [u8; 95] = [
    0x01, 0x03, 0x0C, 0x00, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0,
    0x01, 0x0A, 0x20, 0x01, 0x00, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0,
    0x01, 0x06, 0x20, 0x0F, 0, 0, 0, 0, 0x03, 0, 0, 0, 0, 0, 0, 0, 0, 0x07, 0x00,
    0x01, 0x08, 0x20, 0x20, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0,
    0x01, 0x0A, 0x20, 0x01, 0x01, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0,
]

// Step s's command into out.
fn step_cmd<H: Hci>(a: &Advertiser<H>, s: u8, out: &mut [u8; 36]) {
    let row = (s % 5) as usize * 19
    var i: usize = 0
    while i < 19 {
        out[i] = STEPS[row + i]
        i += 1
    }
    if s == S_PARAMS {
        out[4] = a.units as u8
        out[5] = (a.units >> 8) as u8
        out[6] = a.units as u8
        out[7] = (a.units >> 8) as u8
    } else if s == S_DATA {
        out[4] = a.ad_len
        i = 0
        while i < AD_MAX {
            out[5 + i] = a.ad[i]
            i += 1
        }
    }
}

// Steps first to last, each command answered (its Command Complete or
// Command Status, the opcode its bytes 1 and 2) before the next is sent:
// the first refusal ends it, as do 8 events that answer nothing
// (BadEvent). One await of each transport call for every sequence, so a
// program that uses the Advertiser has its exchange once.
async fn exchange<H: Hci>(a: &mut Advertiser<H>, first: u8, last: u8) -> Result<(), Error> {
    var c: [u8; 36] = [0; 36]
    var ev: [u8; 64] = [0; 64]
    var s = first
    while s <= last {
        step_cmd(a, s, &mut c)
        await a.hci.send(&c[..if s == S_DATA { 36 } else { (c[3] & 15) as usize + 4 }])
        let op = c[1] as u16 | (c[2] as u16) << 8
        var tries: u8 = 0
        loop {
            if tries == 8 {
                return Err(Error.BadEvent)
            }
            let n = await a.hci.recv(&mut ev)
            if let Some(status) = answer(&ev, n, op) {
                if status != 0 {
                    return Err(Error.Status(status))
                }
                break
            }
            tries +%= 1
        }
        if s == S_OFF {
            a.on = false
        } else if s == S_ON {
            a.on = true
        }
        s +%= 1
    }
    Ok(())
}

// An advertiser on hci: the controller reset (HCI_Reset), not advertising.
pub async fn advertiser<H: Hci>(var hci: H) -> Result<Advertiser<H>, Error> {
    var a: Advertiser<H> = Advertiser { hci: hci, ad: [0; 31], ad_len: 0, units: INTERVAL_UNITS, on: false }
    await exchange(&mut a, S_RESET, S_RESET)?
    Ok(a)
}

// doc.pdf's form: an advertiser on hci that will advertise name, the
// controller reset, not advertising yet (set_payload starts it).
// (A name too long is TooLong before anything is sent.)
pub async fn init<H: Hci>(var hci: H, name: &[u8]) -> Result<Advertiser<H>, Error> {
    var a: Advertiser<H> = Advertiser { hci: hci, ad: [0; 31], ad_len: 0, units: INTERVAL_UNITS, on: false }
    a.ad_len = ad_data(name, COMPANY_TEST, &[], &mut a.ad)? as u8
    await exchange(&mut a, S_RESET, S_RESET)?
    Ok(a)
}

// Advertises name with payload (as Manufacturer Specific Data under the
// test company 0xFFFF), not connectable, every interval; disabled first
// when on.
pub async fn advertise<H: Hci>(a: &mut Advertiser<H>, name: &[u8], payload: &[u8], interval: Duration)
    -> Result<(), Error> {
    let units = interval_units(interval)?
    a.ad_len = ad_data(name, COMPANY_TEST, payload, &mut a.ad)? as u8
    a.units = units
    await exchange(a, if a.on { S_OFF } else { S_PARAMS }, S_ON)
}

// payload after the name in the data (none yet: the empty name).
fn renew<H: Hci>(a: &mut Advertiser<H>, payload: &[u8]) -> Result<(), Error> {
    if a.ad_len == 0 {
        a.ad[0] = 2
        a.ad[1] = AD_FLAGS
        a.ad[2] = 0x06
        a.ad[3] = 1
        a.ad[4] = AD_NAME
    }
    a.ad_len = ad_payload(COMPANY_TEST, payload, &mut a.ad)? as u8
    Ok(())
}

// New payload under the same name, while advertising (or before the
// next advertise).
pub async fn update<H: Hci>(a: &mut Advertiser<H>, payload: &[u8]) -> Result<(), Error> {
    renew(a, payload)?
    await exchange(a, S_DATA, S_DATA)
}

// doc.pdf's set_payload: payload under init's name; the first call starts
// advertising (every INTERVAL_UNITS, or advertise's last interval), later
// ones update the data.
pub async fn set_payload<H: Hci>(a: &mut Advertiser<H>, payload: &[u8]) -> Result<(), Error> {
    renew(a, payload)?
    await exchange(a, if a.on { S_DATA } else { S_PARAMS }, if a.on { S_DATA } else { S_ON })
}

// Stops advertising.
pub async fn stop<H: Hci>(a: &mut Advertiser<H>) -> Result<(), Error> {
    await exchange(a, S_OFF, S_OFF)
}

// The advertising data as last sent.
pub fn data<H: Hci>(a: &Advertiser<H>) -> &[u8] { &a.ad[..a.ad_len as usize % 32] }
