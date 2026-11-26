// The traits drivers are written against (doc.pdf, "Rules for what goes
// into drivers/": "A driver is written against hal.traits, never against a
// part or a host"). Dispatch is static: a type implements a trait by
// having its methods, functions in its module whose first parameter is
// the type (docs/bytes.md §6.1), and each instance of a generic calls the
// methods of its own type.

// A byte source (doc.pdf, "Concurrency": "trait UartRx { async fn
// read(&mut self) -> u8 } is the only signature; a Tier 0 implementation
// completes immediately or waits on a flag"). bytes.Framed reads frames
// from one.
pub trait UartRx {
    async fn read(&mut self) -> u8
}

// A byte sink (doc.pdf, "Hardware buses via traits": SpiBus, I2cBus,
// UartTx / UartRx, "one async trait on every tier; .block() where there
// is no executor"; its examples write `await tx.write(b)`). A Tier 0
// implementation completes immediately: hal.uart's soft UART sends the
// byte before its first poll returns, so `.block()` on it is the plain
// call (docs/async.md §10). std.fmt's logger is written against it.
pub trait UartTx {
    async fn write(&mut self, b: u8)
}

// Why an I2C transaction failed: the device did not acknowledge its
// address or a byte the master wrote.
pub enum I2cError { Nack }

// An I2C master (doc.pdf, "Hardware buses via traits": SpiBus, I2cBus,
// UartTx / UartRx, "one async trait on every tier"; the SHT40 driver
// "requires only hal.I2cBus"). addr is the device's 7-bit address
// (0x44 for the SHT40), not shifted. A transaction is a start, the
// address with the direction bit, the bytes, and a stop; write_read is a
// write and a read with a repeated start between them and no stop. A
// Tier 0 bus completes each transaction before its first poll returns,
// so `.block()` on it is the plain call; std.test.MockI2c is one that
// tests run against (docs/tools.md §2.5).
pub trait I2cBus {
    async fn write(&mut self, addr: u8, data: &[u8]) -> Result<(), I2cError>
    async fn read(&mut self, addr: u8, buf: &mut [u8]) -> Result<(), I2cError>
    async fn write_read(&mut self, addr: u8, data: &[u8], buf: &mut [u8]) -> Result<(), I2cError>
}

// ---- DMA (docs/dma.md) ----------------------------------------------------------

// Which way a transfer moves data: from memory to a peripheral's data
// register, or from it into memory.
pub enum DmaDir { ToPeripheral, FromPeripheral }

// What a peripheral's HAL hands the DMA (hal.uart's tx_dma, a program
// stream's dma_to): its data register's bus address, the DREQ that paces
// the transfers (0x3F: none, as fast as the bus goes) and the direction.
// So hal.dma names no peripheral.
pub struct DmaTarget {
    pub addr: u32,
    pub dreq: u8,
    pub dir: DmaDir,
}

// A buffer a DMA may own (docs/dma.md §1): a static claimed once, by
// dma_buffer (dma_buffer16, dma_buffer32), as a pin is claimed. After the
// claim the static's name may not be used anywhere in the program, so
// this affine handle is the only way to its memory; a transfer takes it
// by value and gives it back when the channel is done with it, so nothing
// can touch the buffer in between: it is not there to touch. Its methods
// copy elements in and out and never hand out a reference into it.
pub affine struct DmaBuf<T> {
    s: &mut [T],
    size: u8,
}

// The bus address a reference holds (a number: nothing can be reached
// through it). docs/dma.md §2.
#[intrinsic]
fn addr_of<T>(r: &T) -> u32

// The bus address of the first byte of s, for an engine of hal.accel whose
// DMA channel reads a message where it is (docs/accel.md §4): a number,
// through which nothing can be reached. s must not be empty.
pub fn bytes_addr(s: &[u8]) -> u32 { addr_of(&s[0]) }

// Claims the static s for the DMA: bytes, halfwords or words. s is
// `&mut NAME` of a static var, which nothing else in the program may name
// (docs/manifest.md §7); it must not be empty.
#[claim(s)]
pub fn dma_buffer(s: &mut [u8]) -> DmaBuf<u8> {
    DmaBuf { s: s, size: 1 }
}

#[claim(s)]
pub fn dma_buffer16(s: &mut [u16]) -> DmaBuf<u16> {
    DmaBuf { s: s, size: 2 }
}

#[claim(s)]
pub fn dma_buffer32(s: &mut [u32]) -> DmaBuf<u32> {
    DmaBuf { s: s, size: 4 }
}

// The elements, their size in bytes, and the bus address of the first.
pub fn len<T>(b: &DmaBuf<T>) -> u32 { b.s.len() as u32 }

pub fn size<T>(b: &DmaBuf<T>) -> u8 { b.size }

pub fn addr<T>(b: &DmaBuf<T>) -> u32 { addr_of(&b.s[0]) }

// Element i, and storing v there.
pub fn get<T>(b: &DmaBuf<T>, i: u32) -> T { b.s[i] }

pub fn set<T>(b: &mut DmaBuf<T>, i: u32, v: T) { b.s[i] = v }

// Every element v; src copied in from element at on; elements at.. copied
// out into dst.
pub fn fill<T>(b: &mut DmaBuf<T>, v: T) {
    var i: u32 = 0
    while i < b.s.len() as u32 {
        b.s[i] = v
        i += 1
    }
}

pub fn write<T>(b: &mut DmaBuf<T>, at: u32, src: &[T]) {
    var i: u32 = 0
    while i < src.len() as u32 {
        b.s[at + i] = src[i]
        i += 1
    }
}

pub fn read<T>(b: &DmaBuf<T>, at: u32, dst: &mut [T]) {
    var i: u32 = 0
    while i < dst.len() as u32 {
        dst[i] = b.s[at + i]
        i += 1
    }
}

// The closer (docs/async.md §7): a buffer given up for good, which a
// cancelled task's glue calls. Its static stays claimed and is never
// reached again.
pub fn release<T>(b: DmaBuf<T>) {
    let DmaBuf { s, size } = b
}

// A DMA channel as drivers see it (doc.pdf, "Hardware buses via traits";
// docs/dma.md §4): send moves a buffer's bytes to a peripheral, receive
// fills one from it, each paced by the target's DREQ, and gives the
// buffer back when the channel is done with it. hal.dma's Channel is one;
// its start and done are the same handoff, split so the program runs
// while the bytes move.
pub trait Dma {
    async fn send(&mut self, buf: DmaBuf<u8>, to: DmaTarget) -> DmaBuf<u8>
    async fn receive(&mut self, buf: DmaBuf<u8>, at: DmaTarget) -> DmaBuf<u8>
}

// ---- network devices (docs/net.md §4) -------------------------------------------

// A device that sends and receives Ethernet frames: destination, source,
// EtherType and payload, 14 to 1514 bytes, without the frame check
// sequence (the device adds and checks it, if its medium has one). std.net
// is written against it and nothing else: a wired MAC, a Wi-Fi driver's
// raw transmit and receive, a simulator's model of either.
//
// send returns when the device has taken the frame (copied it, or sent
// it); frames go out in the order they were sent. recv waits for the next
// frame, writes it to buf (cleared first) and gives its length, buf's
// length after the call. A frame the device could not keep is lost
// silently, as on any network. recv must be safe to cancel: the stack
// waits on it in a select, and a cancelled recv has either handed over a
// whole frame or left it with the device.
pub trait NetDevice {
    async fn send(&mut self, frame: &[u8])
    async fn recv(&mut self, buf: &mut [u8; ..1514]) -> usize
}

// A Bluetooth controller's host interface (Core 5.4, Vol 4, Part A, the
// UART transport's packets): drivers.ble is written against it
// (docs/blob_osi.md §7). A packet is whole and starts with its H4 type,
// 0x01 for a command, 0x04 for an event.
//
// send returns when the controller has taken the command. recv waits for
// the next event, writes it to buf and gives its length (an event longer
// than buf is cut to it).
pub trait Hci {
    async fn send(&mut self, packet: &[u8])
    async fn recv(&mut self, buf: &mut [u8]) -> usize
}

// ---- pins and SPI (docs/hal_linux.md) ---------------------------------------

// Why an SPI transfer failed: the controller refused it (on a Linux host,
// the spidev's ioctl failed; a transfer longer than the controller takes).
pub enum SpiError { Bus }

// An SPI master on one chip select (doc.pdf, "Hardware buses via traits":
// SpiBus). transfer clocks max(tx.len(), rx.len()) bytes out and in at once,
// tx's bytes out (an empty tx: zeros) and rx filled with what came in (an
// empty rx: nothing kept); a tx neither empty nor that long is refused.
// hal.linux.spi's Dev is one (docs/hal_linux.md §5).
pub trait SpiBus {
    async fn transfer(&mut self, tx: &[u8], rx: &mut [u8]) -> Result<(), SpiError>
}

// A pin the program drives, and one it reads (hal.gpio's Output and Input
// on a part, hal.linux.gpio's on a Linux host: docs/hal_linux.md §3).
pub trait OutputPin {
    fn set_high(&self)
    fn set_low(&self)
}

pub trait InputPin {
    fn is_high(&self) -> bool
}
