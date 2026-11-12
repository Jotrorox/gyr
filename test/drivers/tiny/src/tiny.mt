// mote: check
// The tiny driver (test/drivers/over.mt): a read of one byte over any
// I2cBus, more than its 10-byte budget.
use hal.traits.I2cBus

pub fn get<B: I2cBus>(bus: &mut B) -> u8 {
    var b: [u8; 1] = [0]
    if bus.read(0x10, &mut b).block().is_err() {
        return 0
    }
    b[0]
}
