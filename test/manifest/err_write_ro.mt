// mote: check --std ../../std --target attiny85
// Writing a read-only field or register. USIDC reports the data output
// collision; USIBR is the buffered copy of USIDR.
use hal.devices.attiny85.{USIBR, USISR}

fn start() {
    USISR.usicnt = 0
    // error@+1: cannot write 'USISR.usidc': the field is read-only
    USISR.usidc = 1
    // error@+1: cannot write 'USIBR': the register is read-only
    USIBR = 0
    // error@+1: cannot write 'USISR.usidc': the field is read-only
    USISR.usidc ^= 1
}
