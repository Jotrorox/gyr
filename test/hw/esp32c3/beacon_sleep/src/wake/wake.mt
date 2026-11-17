// mote: check --std ../../../../../../std
// One wake of the deep-sleep beacon (docs/beacon.md §7): the SHT40 read,
// the Sample with sequence number seq advertised and written COBS-framed
// with a CRC-8, advertised for ADVERTISE, then stopped. Generic over the
// controller, so the board's program and the simulator's run the same
// wake.
use ble
use common.frame
use hal.{i2c, timer, usbjtag}
use hal.traits.Hci
use sht40
use std.bytes

// The node's name in each frame: [u8; ..8], so at most 8 bytes.
const NODE: [u8; ..8] = "c3-desk"

// How long each wake advertises before the part sleeps again.
pub const ADVERTISE_MS: u32 = 3000

pub async fn once<H: Hci>(sensor: &mut sht40.Dev<i2c.I2c>, adv: &mut ble.Advertiser<H>, log: &mut usbjtag.Tx, seq: u16) {
    if let Ok(t) = await sensor.read_celsius() {
        let f = frame.Sample { seq: seq, temp: t, node: NODE }
        let _ = await adv.set_payload(&f.to_bytes())
        for b in bytes.frame(f.to_bytes()) { await log.write(b) }
    }
    await timer.after((ADVERTISE_MS as u64).ms())
    let _ = await adv.stop()
}
