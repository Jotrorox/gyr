// mote: size --std ../../../../std
// The deep-sleep beacon in the simulator (docs/beacon.md §7): src/main.mt
// with the stub controller of ../beacon/sim.mt in place of Espressif's
// (docs/beacon.md §4). The wake is the board's own module; the sleep, the
// RTC timer's wake and rtc_sram are the simulator's deep-sleep model
// (docs/sim_esp.md §15), so the frames on the USB-Serial-JTAG console are
// the board's, a frame per wake, SEQ counting on across the resets.
use ble
use hal.{i2c, power, usbjtag}
use sht40
use wake.once

static var SEQ: u16 in rtc_sram = 0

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

async fn main() -> never {
    var bus = i2c.i2c(GPIO6, GPIO7)
    var sensor = sht40.new(&mut bus)
    var log = usbjtag.tx()
    var adv = (await ble.init(Stub { op: 0 }, b"mote-temp")).expect("ble init")
    await once(&mut sensor, &mut adv, &mut log, SEQ)
    SEQ +%= 1
    bus.leak()
    log.leak()
    power.wake_after(30.s())
    power.sleep(Mode.DeepSleep, wake_on = [RTC_CORE])
}
