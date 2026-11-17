// mote: check --std ../../../../../../std
// doc.pdf's sample task (docs/beacon.md §2): the SHT40 read, the Sample
// advertised and written COBS-framed with a CRC-8, every 5 s. Generic over
// the controller, so the board's program (src/main.mt, Espressif's
// controller over VHCI) and the simulator's (sim.mt, a stub that takes
// every command) run the same task.
use ble
use common.frame
use hal.{i2c, timer, usbjtag}
use hal.traits.Hci
use sht40
use std.bytes

// The node's name in each frame: [u8; ..8], so at most 8 bytes.
const NODE: [u8; ..8] = "c3-desk"

pub async fn sample<H: Hci>(sensor: &mut sht40.Dev<i2c.I2c>, adv: &mut ble.Advertiser<H>, log: &mut usbjtag.Tx)
    -> Result<(), sht40.Error> {
    var seq: u16 = 0
    loop {
        let t = await sensor.read_celsius()?          // q<8,8>
        let f = frame.Sample { seq: seq, temp: t, node: NODE }
        let _ = await adv.set_payload(&f.to_bytes())   // BLE: the struct already is its byte image
        for b in bytes.frame(f.to_bytes()) { await log.write(b) }   // the same bytes, COBS-framed with a CRC
        seq +%= 1
        await timer.after(5.s())
    }
}
