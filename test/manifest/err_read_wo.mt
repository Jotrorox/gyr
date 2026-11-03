// mote: check --std ../../std --target attiny85
// Reading a write-only register or field. No ATtiny85 register is
// write-only as a whole, so CMD is declared here; USITC is a strobe.
use hal.devices.attiny85.USICR

reg CMD @0x50 : bits(u8) { op: 4, arg: 4 } access wo

fn strobe() -> u8 {
    CMD = 0x12
    USICR.usitc = 1
    // error@+1: cannot read 'CMD': the register is write-only
    let c = CMD
    // error@+1: cannot read 'CMD': the register is write-only
    CMD |= 0x01
    // error@+1: cannot write 'CMD.op' alone: every field of 'CMD' is write-only, so the others cannot be read back; assign the whole register
    CMD.op = 3
    // error@+1: cannot read 'USICR.usitc': the field is write-only and reads as 0
    USICR.usitc
}
