// mote: size --std ../../../../std
// The beacon in the simulator (docs/beacon.md §4): src/main.mt's program
// with a stub in place of Espressif's controller, which the simulator
// cannot run (it needs the C3's mask ROM and its radio). The stub takes
// every command (a Command Complete with status 0), so drivers.ble's
// exchanges run; the sample task is the board's, and its frames on the
// USB-Serial-JTAG console are the simulated log test/hw/esp32c3/beacon.sh
// checks with check_beacon.sh.
use ble
use hal.{i2c, usbjtag}
use sample.sample
use sht40

// A controller that takes every command.
struct Stub { op: u16 }

async fn send(s: &mut Stub, packet: &[u8]) { s.op = packet[1] as u16 | (packet[2] as u16) << 8 }

async fn recv(s: &mut Stub, buf: &mut [u8]) -> usize {
    buf[0] = 0x04                                     // an event: Command Complete,
    buf[1] = 0x0E
    buf[2] = 4                                        // 4 bytes of parameters,
    buf[3] = 1
    buf[4] = s.op as u8                               // the command's opcode,
    buf[5] = (s.op >> 8) as u8
    buf[6] = 0                                        // status 0
    7
}

async fn main() {
    var bus = i2c.i2c(GPIO6, GPIO7)
    var sensor = sht40.new(&mut bus)
    var log = usbjtag.tx()
    var adv = (await ble.init(Stub { op: 0 }, b"mote-temp")).expect("ble init")
    let _ = await sample(&mut sensor, &mut adv, &mut log)
    bus.leak()
    log.leak()
}
