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

// ---- encoders --------------------------------------------------------------

fn header(out: &mut [u8], op: u16, len: u8) {
    out[0] = H4_CMD
    out[1] = op as u8
    out[2] = (op >> 8) as u8
    out[3] = len
}

// HCI_Reset into out: its length.
pub fn cmd_reset(out: &mut [u8]) -> usize {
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
pub fn cmd_adv_params(units: u16, connectable: bool, out: &mut [u8]) -> usize {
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
pub fn cmd_adv_data(ad: &[u8], out: &mut [u8]) -> usize {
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
pub fn cmd_adv_enable(on: bool, out: &mut [u8]) -> usize {
    header(out, OP_ADV_ENABLE, 1)
    out[4] = if on { 1 } else { 0 }
    5
}

// The advertising data: Flags (LE General Discoverable, BR/EDR not
// supported), the Complete Local Name, and the payload as Manufacturer
// Specific Data under company (left out when the payload is empty). Its
// length, or TooLong.
pub fn ad_data(name: &[u8], company: u16, payload: &[u8], out: &mut [u8]) -> Result<usize, Error> {
    let need = 3 + 2 + name.len() + if payload.len() > 0 { 4 + payload.len() } else { 0 }
    if need > AD_MAX || out.len() < need {
        return Err(Error.TooLong)
    }
    out[0] = 2
    out[1] = AD_FLAGS
    out[2] = 0x06
    out[3] = (name.len() + 1) as u8
    out[4] = AD_NAME
    var i: usize = 0
    while i < name.len() {
        out[5 + i] = name[i]
        i += 1
    }
    var at = 5 + name.len()
    if payload.len() > 0 {
        out[at] = (payload.len() + 3) as u8
        out[at + 1] = AD_MANUFACTURER
        out[at + 2] = company as u8
        out[at + 3] = (company >> 8) as u8
        i = 0
        while i < payload.len() {
            out[at + 4 + i] = payload[i]
            i += 1
        }
        at += 4 + payload.len()
    }
    Ok(at)
}

// What event ev says about command op: Some(status) for its Command
// Complete (the first return parameter) or Command Status; None for any
// other event.
pub fn answer(ev: &[u8], op: u16) -> Option<u8> {
    if ev.len() < 3 || ev[0] != H4_EVENT || ev.len() < 3 + ev[2] as usize {
        return None
    }
    if ev[1] == 0x0E && ev[2] >= 4 && (ev[4] as u16 | (ev[5] as u16) << 8) == op {
        return Some(ev[6])
    }
    if ev[1] == 0x0F && ev[2] >= 4 && (ev[5] as u16 | (ev[6] as u16) << 8) == op {
        return Some(ev[3])
    }
    None
}

// ---- the Advertiser ------------------------------------------------------------

// An advertiser on controller hci, its data, and whether it is on.
pub struct Advertiser<H: Hci> {
    pub hci: H,        // the controller's transport
    ad: [u8; 31],
    ad_len: usize,
    pub on: bool,
}

// Sends the command in pkt[..n] and waits for its answer: Ok, the
// controller's refusal, or BadEvent after 8 events that are not its.
async fn command<H: Hci>(hci: &mut H, pkt: &[u8], op: u16) -> Result<(), Error> {
    await hci.send(pkt)
    var ev: [u8; 64] = [0; 64]
    var tries: u8 = 0
    while tries < 8 {
        let n = await hci.recv(&mut ev)
        if let Some(status) = answer(&ev[..n], op) {
            return if status == 0 { Ok(()) } else { Err(Error.Status(status)) }
        }
        tries += 1
    }
    Err(Error.BadEvent)
}

// An advertiser on hci: the controller reset (HCI_Reset), not advertising.
pub async fn advertiser<H: Hci>(var hci: H) -> Result<Advertiser<H>, Error> {
    var pkt: [u8; 4] = [0; 4]
    let n = cmd_reset(&mut pkt)
    await command(&mut hci, &pkt[..n], OP_RESET)?
    Ok(Advertiser { hci: hci, ad: [0; 31], ad_len: 0, on: false })
}

// Advertises name with payload (as Manufacturer Specific Data under the
// test company 0xFFFF), not connectable, every interval.
pub async fn advertise<H: Hci>(a: &mut Advertiser<H>, name: &[u8], payload: &[u8], interval: Duration)
    -> Result<(), Error> {
    let units = interval_units(interval)?
    let len = ad_data(name, COMPANY_TEST, payload, &mut a.ad)?
    a.ad_len = len
    var pkt: [u8; 36] = [0; 36]
    if a.on {
        let n = cmd_adv_enable(false, &mut pkt)
        await command(&mut a.hci, &pkt[..n], OP_ADV_ENABLE)?
        a.on = false
    }
    var n = cmd_adv_params(units, false, &mut pkt)
    await command(&mut a.hci, &pkt[..n], OP_ADV_PARAMS)?
    n = cmd_adv_data(&a.ad[..len], &mut pkt)
    await command(&mut a.hci, &pkt[..n], OP_ADV_DATA)?
    n = cmd_adv_enable(true, &mut pkt)
    await command(&mut a.hci, &pkt[..n], OP_ADV_ENABLE)?
    a.on = true
    Ok(())
}

// New payload under the same name, while advertising (or before the
// next advertise): the name is the data's second structure.
pub async fn update<H: Hci>(a: &mut Advertiser<H>, payload: &[u8]) -> Result<(), Error> {
    var name: [u8; 29] = [0; 29]
    let nlen = if a.ad_len > 4 { a.ad[3] as usize - 1 } else { 0 }
    var i: usize = 0
    while i < nlen {
        name[i] = a.ad[5 + i]
        i += 1
    }
    let len = ad_data(&name[..nlen], COMPANY_TEST, payload, &mut a.ad)?
    a.ad_len = len
    var pkt: [u8; 36] = [0; 36]
    let n = cmd_adv_data(&a.ad[..len], &mut pkt)
    await command(&mut a.hci, &pkt[..n], OP_ADV_DATA)
}

// Stops advertising.
pub async fn stop<H: Hci>(a: &mut Advertiser<H>) -> Result<(), Error> {
    var pkt: [u8; 5] = [0; 5]
    let n = cmd_adv_enable(false, &mut pkt)
    await command(&mut a.hci, &pkt[..n], OP_ADV_ENABLE)?
    a.on = false
    Ok(())
}

// The advertising data as last sent.
pub fn data<H: Hci>(a: &Advertiser<H>) -> &[u8] { &a.ad[..a.ad_len] }
