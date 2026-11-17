// drivers.ble against a mock controller (docs/blob_osi.md §7): every
// command's bytes as the Core Specification lays them out (5.4, Vol 4,
// Part E, §5.4.1 and §7), the advertising data's structures (CSS v11,
// Part A), the events that answer a command, and the Advertiser's
// sequences, refusals and limits. No radio and no blob: the paths that do
// not need one.
use std.test
use ble

// A controller that answers each command with its Command Complete, the
// status `refuse` for the command numbered `refuse_at` (0: none); it
// keeps every byte it was sent.
struct Mock {
    log: [u8; 256],
    len: usize,
    cmds: u8,
    refuse_at: u8,
    refuse: u8,
    last_op: u16,
    noise: u8,     // events that answer nothing, sent before each answer
}

fn mock() -> Mock { Mock { log: [0; 256], len: 0, cmds: 0, refuse_at: 0, refuse: 0, last_op: 0, noise: 0 } }

async fn send(m: &mut Mock, packet: &[u8]) {
    var i: usize = 0
    while i < packet.len() && m.len < 256 {
        m.log[m.len] = packet[i]
        m.len += 1
        i += 1
    }
    m.cmds += 1
    m.last_op = packet[1] as u16 | (packet[2] as u16) << 8
}

async fn recv(m: &mut Mock, buf: &mut [u8]) -> usize {
    if m.noise > 0 {
        m.noise -= 1
        // LE Meta, an advertising report nobody asked for
        buf[0] = 0x04
        buf[1] = 0x3E
        buf[2] = 1
        buf[3] = 0x02
        return 4
    }
    buf[0] = 0x04
    buf[1] = 0x0E
    buf[2] = 4
    buf[3] = 1
    buf[4] = m.last_op as u8
    buf[5] = (m.last_op >> 8) as u8
    buf[6] = if m.cmds == m.refuse_at { m.refuse } else { 0 }
    7
}

fn same(got: &[u8], want: &[u8]) -> bool {
    if got.len() != want.len() {
        return false
    }
    var i: usize = 0
    while i < want.len() {
        if got[i] != want[i] {
            return false
        }
        i += 1
    }
    true
}

const RESET: [u8; 4] = [0x01, 0x03, 0x0C, 0x00]

#[test]
fn reset_command() {
    var b: [u8; 36] = [0; 36]
    assert(ble.cmd_reset(&mut b) == 4 && same(&b[..4], &RESET))
}

#[test]
fn advertising_parameters() {
    var b: [u8; 36] = [0; 36]
    // 100 ms is 160 units of 0.625 ms; ADV_NONCONN_IND (3), all channels (7)
    let want: [u8; 19] = [0x01, 0x06, 0x20, 0x0F, 0xA0, 0x00, 0xA0, 0x00, 0x03, 0, 0, 0, 0, 0, 0, 0, 0, 0x07, 0x00]
    assert(ble.cmd_adv_params(ble.interval_units(100.ms()).unwrap(), false, &mut b) == 19)
    assert(same(&b[..19], &want))
    assert(ble.cmd_adv_params(32, true, &mut b) == 19 && b[8] == 0x00 && b[4] == 0x20)
}

#[test]
fn interval_range() {
    assert(ble.interval_units(20.ms()).unwrap() == 0x0020)
    assert(ble.interval_units(10240.ms()).unwrap() == 0x4000)
    assert(ble.interval_units(1.s()).unwrap() == 1600)
    assert(ble.interval_units(19999.us()).is_err())
    assert(ble.interval_units(10241.ms()).is_err())
}

#[test]
fn advertising_data_structures() {
    var ad: [u8; 31] = [0; 31]
    let p: [u8; 3] = [1, 2, 3]
    let n = ble.ad_data(b"mote-temp", 0xFFFF, &p, &mut ad).unwrap()
    let want: [u8; 21] = [
        2, 0x01, 0x06,                                                      // Flags
        10, 0x09, 0x6D, 0x6F, 0x74, 0x65, 0x2D, 0x74, 0x65, 0x6D, 0x70,    // "mote-temp"
        6, 0xFF, 0xFF, 0xFF, 1, 2, 3,                                       // company 0xFFFF, the payload
    ]
    assert(n == 21 && same(&ad[..n], &want))
    // no payload: no manufacturer structure
    assert(ble.ad_data(b"x", 0xFFFF, &p[..0], &mut ad).unwrap() == 6)
}

#[test]
fn advertising_data_limit() {
    var ad: [u8; 31] = [0; 31]
    let p: [u8; 12] = [0; 12]
    // 3 + (2 + 12) + (4 + 12) = 33 > 31
    assert(ble.ad_data(b"twelve chars", 0xFFFF, &p, &mut ad).is_err())
    // 3 + (2 + 10) + (4 + 12) = 31: exactly
    assert(ble.ad_data(b"ten chars!", 0xFFFF, &p, &mut ad).unwrap() == 31)
}

#[test]
fn data_and_enable_commands() {
    var b: [u8; 36] = [0; 36]
    let ad: [u8; 3] = [2, 0x01, 0x06]
    assert(ble.cmd_adv_data(&ad, &mut b) == 36)
    assert(b[1] == 0x08 && b[2] == 0x20 && b[3] == 32 && b[4] == 3 && b[5] == 2 && b[7] == 0x06 && b[8] == 0)
    assert(b[35] == 0)
    assert(ble.cmd_adv_enable(true, &mut b) == 5 && b[1] == 0x0A && b[2] == 0x20 && b[3] == 1 && b[4] == 1)
}

#[test]
fn events_that_answer() {
    var complete: [u8; 64] = [0; 64]
    var status: [u8; 64] = [0; 64]
    var meta: [u8; 64] = [0; 64]
    let c: [u8; 7] = [0x04, 0x0E, 4, 1, 0x03, 0x0C, 0x00]
    let s: [u8; 7] = [0x04, 0x0F, 4, 0x0C, 1, 0x06, 0x20]
    let m: [u8; 4] = [0x04, 0x3E, 1, 0x02]
    var i: usize = 0
    while i < 7 {
        complete[i] = c[i]
        status[i] = s[i]
        if i < 4 {
            meta[i] = m[i]
        }
        i += 1
    }
    assert(ble.answer(&complete, 7, ble.OP_RESET).unwrap() == 0)
    assert(ble.answer(&complete, 7, ble.OP_ADV_DATA).is_none())
    assert(ble.answer(&status, 7, ble.OP_ADV_PARAMS).unwrap() == 0x0C)
    assert(ble.answer(&meta, 4, ble.OP_RESET).is_none())
    assert(ble.answer(&complete, 5, ble.OP_RESET).is_none())     // cut short
}

#[test]
fn advertiser_sequence() {
    var a = ble.advertiser(mock()).block().unwrap()
    let p: [u8; 2] = [0x12, 0x34]
    assert(a.advertise(b"mote-temp", &p, 1.s()).block().is_ok())
    assert(a.on)
    // reset, parameters, data, enable: 4 + 19 + 36 + 5 bytes
    assert(a.hci.cmds == 4 && a.hci.len == 64)
    assert(same(&a.hci.log[..4], &RESET))
    assert(a.hci.log[4 + 1] == 0x06 && a.hci.log[4 + 4] == 0x40 && a.hci.log[4 + 5] == 0x06)   // 1600 units
    assert(a.hci.log[23 + 1] == 0x08 && a.hci.log[23 + 4] == 20)
    assert(a.hci.log[59 + 1] == 0x0A && a.hci.log[59 + 4] == 1)
    // new data while on: one LE Set Advertising Data, the name kept
    let q: [u8; 3] = [9, 8, 7]
    assert(a.update(&q).block().is_ok())
    assert(a.hci.cmds == 5 && a.data().len() == 21 && a.data()[4] == 0x09 && a.data()[20] == 7)
    // advertise again while on: disabled first
    assert(a.advertise(b"m", &q, 20.ms()).block().is_ok() && a.hci.cmds == 9)
    assert(a.stop().block().is_ok() && !a.on)
}

#[test]
fn advertiser_refusals() {
    var m = mock()
    m.refuse_at = 1
    m.refuse = 0x0C    // Command Disallowed
    let r = ble.advertiser(m).block()
    assert(r.is_err())
    var m2 = mock()
    m2.refuse_at = 3   // the data command after reset and parameters
    m2.refuse = 0x12   // Invalid HCI Command Parameters
    var a = ble.advertiser(m2).block().unwrap()
    let p: [u8; 1] = [1]
    match a.advertise(b"x", &p, 1.s()).block() {
        Err(ble.Error.Status(s)) => assert(s == 0x12 && !a.on),
        _ => assert(false),
    }
    // nothing sent for an interval out of range or data too long
    let before = a.hci.cmds
    assert(a.advertise(b"x", &p, 5.ms()).block().is_err() && a.hci.cmds == before)
}

#[test]
fn events_that_answer_nothing_are_skipped() {
    var m = mock()
    m.noise = 3
    assert(ble.advertiser(m).block().is_ok())
    var m2 = mock()
    m2.noise = 9       // more than 8 events that answer nothing: BadEvent
    assert(ble.advertiser(m2).block().is_err())
}

// doc.pdf's form (docs/blob_osi.md §7): init resets the controller and
// keeps the name; the first set_payload starts advertising (parameters at
// 1600 units, 1 s; the data; enable), later ones send the data alone. The
// beacon's Sample, 13 bytes, under the 9 of mote-temp fills the 31 bytes:
// flags 3, name 2 + 9, manufacturer data 4 + 13.
#[test]
fn init_then_set_payload() {
    var a = ble.init(mock(), b"mote-temp").block().unwrap()
    assert(a.hci.cmds == 1 && !a.on && a.data().len() == 14 && a.data()[3] == 10 && a.data()[13] == 0x70)
    let s: [u8; 13] = [0, 0, 0x80, 0x16, 7, 0x63, 0x33, 0x2D, 0x64, 0x65, 0x73, 0x6B, 0]
    assert(a.set_payload(&s).block().is_ok())
    assert(a.on && a.hci.cmds == 4 && a.hci.len == 64)
    assert(a.hci.log[4 + 1] == 0x06 && a.hci.log[4 + 4] == 0x40 && a.hci.log[4 + 5] == 0x06)
    assert(a.hci.log[23 + 1] == 0x08 && a.hci.log[23 + 4] == 31 && a.hci.log[59 + 4] == 1)
    let d = a.data()
    assert(d.len() == 31 && d[14] == 16 && d[15] == 0xFF && d[16] == 0xFF && d[17] == 0xFF && d[20] == 0x80)
    var t = s
    t[0] = 1
    assert(a.set_payload(&t).block().is_ok() && a.hci.cmds == 5 && a.data()[18] == 1)
    // a payload that does not fit beside the name: TooLong, nothing sent
    let big: [u8; 14] = [1; 14]
    assert(a.set_payload(&big).block().is_err() && a.hci.cmds == 5)
    // set_payload without init: the empty name
    var b = ble.advertiser(mock()).block().unwrap()
    assert(b.set_payload(&s).block().is_ok() && b.data().len() == 22 && b.data()[3] == 1)
}
