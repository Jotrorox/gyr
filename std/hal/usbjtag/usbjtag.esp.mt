// The USB-Serial-JTAG port on an ESP part (docs/manifest.md §24.6): the
// ESP32-C3's built-in USB serial port as a hal.traits.UartTx and UartRx,
// the part's default console (the manifest's CONSOLE). A board needs
// nothing but its USB cable; the host sees a CDC-ACM port (/dev/ttyACM0,
// /dev/cu.usbmodem…) at whatever baud it asks for, so the type has none:
//
//     var log = fmt.logger(usbjtag.tx())
//
// Bytes go into the IN endpoint's 64-byte FIFO, which goes to the host
// when it is full or when the program flushes it (EP1_CONF's wr_done).
// write flushes after each byte, as ESP-IDF's console does after each
// write: a deferred log record (docs/fmt.md) has no end the port could
// see, so a byte goes out as soon as it is written. The FIFO is busy
// until the host takes the packet: a write waits for room at most WAIT
// polls (about a millisecond, a USB frame) and drops its byte; once one
// is dropped (no host listening) the next writes do not wait, until the
// host takes a packet again, so a board logs on with nothing plugged in.
// The port's pins, GPIO18 and GPIO19, are the USB pads: a program that
// claims them for something else turns the console off.

// The transmitter and the receiver: the port has no pin to claim and no
// baud.
pub affine struct Tx { lost: u32, dropping: bool }
pub affine struct Rx { got: u32 }

// The polls a write waits for room before it drops its byte: about a
// millisecond at 160 MHz (eight cycles a poll), a USB full-speed frame.
const WAIT: u32 = 20000

pub fn tx() -> Tx { Tx { lost: 0, dropping: false } }

pub fn rx() -> Rx { Rx { got: 0 } }

// Sends b (UartTx's method: async, and it never suspends), and flushes it.
pub async fn write(t: &mut Tx, b: u8) {
    var n: u32 = 0
    while USB_DEVICE_EP1_CONF.serial_in_ep_data_free == 0 {
        n += 1
        if t.dropping || n == WAIT {
            t.lost +%= 1
            t.dropping = true
            return
        }
    }
    t.dropping = false
    USB_DEVICE_EP1 = b as u32
    flush(t)
}

// What is in the FIFO goes to the host now.
pub fn flush(t: &mut Tx) { USB_DEVICE_EP1_CONF = 1 }

// The bytes dropped for want of a host.
pub fn lost(t: &Tx) -> u32 { t.lost }

// Whether a host is on the bus: a start-of-frame came since the last look
// (INT_RAW's sof_int_raw, then cleared). A host sends an SOF every
// millisecond on a full-speed bus, and none while the device is off it
// (ESP-IDF's usb_serial_jtag_connection_monitor.c counts a host this way).
pub fn connected() -> bool {
    if USB_DEVICE_INT_RAW.sof_int_raw == 0 { return false }
    USB_DEVICE_INT_CLR = 1 << 1   // sof_int_clr
    true
}

// Waits for a host after a boot (docs/power.md §7): up to `max` for its
// first SOF, then `settle` more for its port to open (the SOF comes when
// the host has reset the port; enumeration, its driver and a monitor's
// reopen follow, and a byte sent before a terminal has the port open is
// lost). Whether a host came.
pub fn wait_host(max: Duration, settle: Duration) -> bool {
    var waited = 0.ms()
    USB_DEVICE_INT_CLR = 1 << 1
    while !connected() {
        if waited >= max { return false }
        1.ms().spin()
        waited = waited + 1.ms()
    }
    settle.spin()
    true
}

// Waits up to `max` for the host to take what was written (ESP-IDF's
// usb_serial_jtag_wait_tx_done: a flush, then the FIFO free again), so a
// sleep that powers the port down loses nothing. Whether it did.
pub fn wait_sent(t: &mut Tx, max: Duration) -> bool {
    var waited = 0.us()
    flush(t)
    while USB_DEVICE_EP1_CONF.serial_in_ep_data_free == 0 {
        if waited >= max { return false }
        100.us().spin()
        waited = waited + 100.us()
    }
    true
}

// The next byte from the host (UartRx's method): it waits on the OUT
// endpoint, and never suspends.
pub async fn read(r: &mut Rx) -> u8 {
    while USB_DEVICE_EP1_CONF.serial_out_ep_data_avail == 0 {}
    r.got +%= 1
    USB_DEVICE_EP1.rdwr_byte as u8
}
