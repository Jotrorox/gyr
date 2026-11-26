// hal.linux.spi: an SPI device, /dev/spidevX.Y (linux/spi/spidev.h;
// docs/hal_linux.md §5), as a hal.traits.SpiBus:
//
//     var dev = spi.open("/dev/spidev0.0", spi.MODE_0, 1_000_000)?
//     await dev.transfer(&tx, &mut rx)?
//
// open sets the mode, eight bits a word and the clock (SPI_IOC_WR_MODE,
// SPI_IOC_WR_BITS_PER_WORD, SPI_IOC_WR_MAX_SPEED_HZ); a transfer is one
// SPI_IOC_MESSAGE(1) with its struct spi_ioc_transfer, full duplex, the
// chip select held for it. The ioctl waits for the controller: open's Dev
// makes it on a thread of its own when an executor runs
// (hal.linux.offload), open_blocking's on the spot (docs/hal_linux.md
// §2.2). No kernel module simulates an spidev, so this module is tested
// through its layout (test/hal_linux/layout.mt against the kernel's
// headers), not against a device; a board's run is for when one is there.

use hal.host
use hal.host.{Errno, Fd}
use hal.linux
use hal.linux.{Ioctl, Spot}
use hal.linux.offload
use hal.linux.offload.Offload
use hal.traits.SpiError
use os.sys

// The clock's polarity and phase (SPI_CPOL, SPI_CPHA).
pub const MODE_0: u8 = 0
pub const MODE_1: u8 = 1
pub const MODE_2: u8 = 2
pub const MODE_3: u8 = 3

// The requests (_IOW('k', nr, size)).
pub const WR_MODE: u64 = 0x4001_6B01
pub const WR_BITS_PER_WORD: u64 = 0x4001_6B03
pub const WR_MAX_SPEED_HZ: u64 = 0x4004_6B04
pub const WR_MODE32: u64 = 0x4004_6B05

// SPI_IOC_MESSAGE(n): n struct spi_ioc_transfer at once.
pub fn message(n: u64) -> u64 { linux.ioc(linux.IOC_WRITE, 0x6B, 0, n * 32) }

// struct spi_ioc_transfer (c: the lp64 ABI's layout, 32 bytes).
pub struct Transfer c {
    pub tx_buf: u64,
    pub rx_buf: u64,
    pub len: u32,
    pub speed_hz: u32,
    pub delay_usecs: u16,
    pub bits_per_word: u8,
    pub cs_change: u8,
    pub tx_nbits: u8,
    pub rx_nbits: u8,
    pub word_delay_usecs: u8,
    pub pad: u8,
}

// A device: its descriptor, its clock, and how it makes the ioctl.
pub affine struct Dev<D: Ioctl> {
    fd: Fd,
    speed_hz: u32,
    d: D,
}

fn setup(path: &[u8], mode: u8, speed_hz: u32) -> Result<Fd, Errno> {
    let fd = linux.open(path)?
    var m: u8 = mode
    var bits: u8 = 8
    var hz: u32 = speed_hz
    var r = linux.ioctl(&fd, WR_MODE, host.addr_of(&m))
    if r.is_ok() {
        r = linux.ioctl(&fd, WR_BITS_PER_WORD, host.addr_of(&bits))
    }
    if r.is_ok() {
        r = linux.ioctl(&fd, WR_MAX_SPEED_HZ, host.addr_of(&hz))
    }
    match r {
        Ok(_) => Ok(fd),
        Err(e) => {
            let _ = sys.close(fd)
            Err(e)
        }
    }
}

// The device at path, in mode, clocked at speed_hz, its transfers awaited.
pub fn open(path: &[u8], mode: u8, speed_hz: u32) -> Result<Dev<Offload>, Errno> {
    let fd = setup(path, mode, speed_hz)?
    Ok(Dev { fd: fd, speed_hz: speed_hz, d: offload.offload() })
}

// The same, its transfers made on the spot.
pub fn open_blocking(path: &[u8], mode: u8, speed_hz: u32) -> Result<Dev<Spot>, Errno> {
    let fd = setup(path, mode, speed_hz)?
    Ok(Dev { fd: fd, speed_hz: speed_hz, d: linux.spot() })
}

// hal.traits.SpiBus: max(tx.len(), rx.len()) bytes out and in, the chip
// select held. A tx shorter than rx: the kernel clocks zeros past its end
// only when tx is empty (tx_buf 0), so a shorter non-empty tx is refused.
pub async fn transfer<D: Ioctl>(s: &mut Dev<D>, tx: &[u8], rx: &mut [u8]) -> Result<(), SpiError> {
    let n = if tx.len() > rx.len() { tx.len() } else { rx.len() }
    if tx.len() != 0 && tx.len() != n {
        return Err(SpiError.Bus)
    }
    if n == 0 {
        return Ok(())
    }
    var t = Transfer {
        tx_buf: if tx.len() > 0 { host.addr(tx) as u64 } else { 0 },
        rx_buf: if rx.len() > 0 { host.addr(rx) as u64 } else { 0 },
        len: n as u32,
        speed_hz: s.speed_hz,
        delay_usecs: 0,
        bits_per_word: 8,
        cs_change: 0,
        tx_nbits: 0,
        rx_nbits: 0,
        word_delay_usecs: 0,
        pad: 0,
    }
    let r = await s.d.call(&s.fd, message(1), host.addr_of(&t))
    // t stays in the task's state until the ioctl is done
    let _ = t.len
    match r {
        Ok(_) => Ok(()),
        Err(_) => Err(SpiError.Bus),
    }
}

// tx out, nothing read back; rx in, zeros out.
pub async fn write<D: Ioctl>(s: &mut Dev<D>, tx: &[u8]) -> Result<(), SpiError> {
    var none: [u8; 0] = []
    await transfer(s, tx, &mut none)
}

pub async fn read<D: Ioctl>(s: &mut Dev<D>, rx: &mut [u8]) -> Result<(), SpiError> {
    let none: [u8; 0] = []
    await transfer(s, &none, rx)
}

// The closer.
pub fn close<D: Ioctl>(s: Dev<D>) {
    let Dev { fd: fd, speed_hz: hz, d: d } = s
    let _ = sys.close(fd)
}
