// The USB-Serial-JTAG port on an ESP part (docs/manifest.md §24.6): the
// ESP32-C3's built-in USB serial port as a hal.traits.UartTx and UartRx,
// the part's default console (the manifest's CONSOLE). A board needs
// nothing but its USB cable; the host sees a CDC-ACM port (/dev/ttyACM0,
// /dev/cu.usbmodem…) at whatever baud it asks for, so the type has none:
//
//     var log = fmt.logger(usbjtag.tx())
//
// Bytes go into the IN endpoint's 64-byte FIFO, which goes to the host
// when it is full or when the program flushes it (EP1_CONF's wr_done):
// write flushes at each newline, so a log record leaves whole. With no
// host listening the FIFO stays full: a write then waits for room at most
// WAIT polls and drops its byte, so a board logs on with nothing plugged
// in. The port's pins, GPIO18 and GPIO19, are the USB pads: a program that
// claims them for something else turns the console off.

// The transmitter and the receiver: the port has no pin to claim and no
// baud.
pub affine struct Tx { lost: u32 }
pub affine struct Rx { got: u32 }

// The polls a write waits for room before it drops its byte: about 10 µs
// at 160 MHz, longer than a packet takes to a host that listens.
const WAIT: u32 = 400

pub fn tx() -> Tx { Tx { lost: 0 } }

pub fn rx() -> Rx { Rx { got: 0 } }

// Sends b (UartTx's method: async, and it never suspends); at a newline,
// the packet goes.
pub async fn write(t: &mut Tx, b: u8) {
    var n: u32 = 0
    while USB_DEVICE_EP1_CONF.serial_in_ep_data_free == 0 {
        n += 1
        if n == WAIT {
            t.lost +%= 1
            return
        }
    }
    USB_DEVICE_EP1 = b as u32
    if b == b'\n' { flush(t) }
}

// What is in the FIFO goes to the host now.
pub fn flush(t: &mut Tx) { USB_DEVICE_EP1_CONF = 1 }

// The bytes dropped for want of a host.
pub fn lost(t: &Tx) -> u32 { t.lost }

// The next byte from the host (UartRx's method): it waits on the OUT
// endpoint, and never suspends.
pub async fn read(r: &mut Rx) -> u8 {
    while USB_DEVICE_EP1_CONF.serial_out_ep_data_avail == 0 {}
    r.got +%= 1
    USB_DEVICE_EP1.rdwr_byte as u8
}
