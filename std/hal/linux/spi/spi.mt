// hal.linux.spi: Linux SPI character device (/dev/spidevX.Y)
// (docs/hosted_hal.md, Task 80). Configures mode and clock speed via
// SPI_IOC_WR_MODE and SPI_IOC_WR_MAX_SPEED_HZ and performs full-duplex
// transfers via SPI_IOC_MESSAGE(1). Because spidev ioctls cannot be submitted
// directly to io_uring, async transfer/read/write execute with thread.blocking
// offload semantics.

use hal.host.{Errno, Fd, HostOs, fd_raw as raw_of}
use os.sys

// Linux include/uapi/linux/spi/spidev.h ioctl numbers.
pub const SPI_IOC_MESSAGE_1: usize = 0x4020_6B00
pub const SPI_IOC_WR_MODE: usize = 0x4001_6B01
pub const SPI_IOC_WR_BITS_PER_WORD: usize = 0x4001_6B03
pub const SPI_IOC_WR_MAX_SPEED_HZ: usize = 0x4004_6B04

pub const SPI_TRANSFER_SIZE: usize = 32

pub enum SpiMode {
    Mode0,
    Mode1,
    Mode2,
    Mode3,
}

fn mode_bits(m: SpiMode) -> u8 {
    match m {
        SpiMode.Mode0 => 0,
        SpiMode.Mode1 => 1,
        SpiMode.Mode2 => 2,
        SpiMode.Mode3 => 3,
    }
}

pub struct SpiTransfer {
    pub tx_buf: u64,
    pub rx_buf: u64,
    pub len: u32,
    pub speed_hz: u32,
    pub delay_usecs: u16,
    pub bits_per_word: u8,
    pub cs_change: u8,
}

pub affine struct SpiDev {
    fd: Fd,
    mode: SpiMode,
    speed_hz: u32,
    bits_per_word: u8,
}

fn put_u16le(b: &mut [u8], off: usize, v: u16) {
    b[off] = (v & 0xFF) as u8
    b[off + 1] = ((v >> 8) & 0xFF) as u8
}

fn put_u32le(b: &mut [u8], off: usize, v: u32) {
    b[off] = (v & 0xFF) as u8
    b[off + 1] = ((v >> 8) & 0xFF) as u8
    b[off + 2] = ((v >> 16) & 0xFF) as u8
    b[off + 3] = ((v >> 24) & 0xFF) as u8
}

fn put_u64le(b: &mut [u8], off: usize, v: u64) {
    var i: usize = 0
    while i < 8 {
        b[off + i] = ((v >> (i * 8)) & 0xFF) as u8
        i += 1
    }
}

fn encode_transfer(t: &SpiTransfer, out: &mut [u8; 32]) {
    put_u64le(out, 0, t.tx_buf)
    put_u64le(out, 8, t.rx_buf)
    put_u32le(out, 16, t.len)
    put_u32le(out, 20, t.speed_hz)
    put_u16le(out, 24, t.delay_usecs)
    out[26] = t.bits_per_word
    out[27] = t.cs_change
}

// Opens /dev/spidevX.Y and applies mode, 8 bits/word, and max speed.
pub fn open(path: Str, mode: SpiMode, speed_hz: u32) -> Result<SpiDev, Errno> {
    match HOST.os {
        HostOs.Linux => {}
        _ => return Err(sys.enotsup()),
    }
    let fd = sys.os_open(path, sys.O_RDWR | sys.o_cloexec(), 0)?
    var dev = SpiDev {
        fd: fd,
        mode: mode,
        speed_hz: speed_hz,
        bits_per_word: 8,
    }
    match set_mode(&mut dev, mode) {
        Ok(_) => {}
        Err(e) => {
            let _ = close(dev)
            return Err(e)
        }
    }
    match set_max_speed_hz(&mut dev, speed_hz) {
        Ok(_) => Ok(dev),
        Err(e) => {
            let _ = close(dev)
            Err(e)
        }
    }
}

// Configures SPI clock polarity/phase via SPI_IOC_WR_MODE.
pub fn set_mode(s: &mut SpiDev, mode: SpiMode) -> Result<(), Errno> {
    var arg: [u8; 1] = [mode_bits(mode)]
    let _ = sys.os_ioctl_buf(&s.fd, SPI_IOC_WR_MODE, &mut arg)?
    s.mode = mode
    Ok(())
}

// Configures maximum SPI bus frequency via SPI_IOC_WR_MAX_SPEED_HZ.
pub fn set_max_speed_hz(s: &mut SpiDev, speed_hz: u32) -> Result<(), Errno> {
    var arg: [u8; 4] = [0; 4]
    put_u32le(&mut arg, 0, speed_hz)
    let _ = sys.os_ioctl_buf(&s.fd, SPI_IOC_WR_MAX_SPEED_HZ, &mut arg)?
    s.speed_hz = speed_hz
    Ok(())
}

pub fn set_bits_per_word(s: &mut SpiDev, bits: u8) -> Result<(), Errno> {
    var arg: [u8; 1] = [bits]
    let _ = sys.os_ioctl_buf(&s.fd, SPI_IOC_WR_BITS_PER_WORD, &mut arg)?
    s.bits_per_word = bits
    Ok(())
}

// Full-duplex SPI transaction via SPI_IOC_MESSAGE(1).
// tx and rx must have the same length (or one may be empty for half-duplex).
pub async fn transfer(s: &mut SpiDev, tx: &[u8], rx: &mut [u8]) -> Result<usize, Errno> {
    let n = if tx.len() > 0 && rx.len() > 0 {
        if tx.len() != rx.len() {
            return Err(sys.einval())
        }
        tx.len()
    } else if tx.len() > 0 {
        tx.len()
    } else {
        rx.len()
    }
    if n == 0 {
        return Ok(0)
    }
    let tx_addr: u64 = if tx.len() > 0 { sys.os_addr_of_bytes(tx) as u64 } else { 0 }
    let rx_addr: u64 = if rx.len() > 0 { sys.os_addr_of_mut_bytes(rx) as u64 } else { 0 }
    let xfer = SpiTransfer {
        tx_buf: tx_addr,
        rx_buf: rx_addr,
        len: n as u32,
        speed_hz: s.speed_hz,
        delay_usecs: 0,
        bits_per_word: s.bits_per_word,
        cs_change: 0,
    }
    var raw: [u8; 32] = [0; 32]
    encode_transfer(&xfer, &mut raw)
    let _ = sys.os_ioctl_buf(&s.fd, SPI_IOC_MESSAGE_1, &mut raw)?
    Ok(n)
}

// Half-duplex SPI write via SPI_IOC_MESSAGE(1).
pub async fn write(s: &mut SpiDev, tx: &[u8]) -> Result<(), Errno> {
    var empty: [u8; 0] = []
    let _ = (await transfer(s, tx, &mut empty))?
    Ok(())
}

// Half-duplex SPI read via SPI_IOC_MESSAGE(1).
pub async fn read(s: &mut SpiDev, rx: &mut [u8]) -> Result<(), Errno> {
    let empty: [u8; 0] = []
    let _ = (await transfer(s, &empty, rx))?
    Ok(())
}

pub fn speed_hz(s: &SpiDev) -> u32 {
    s.speed_hz
}

pub fn fd_raw(s: &SpiDev) -> i32 {
    raw_of(&s.fd)
}

pub fn close(s: SpiDev) -> Result<(), Errno> {
    let SpiDev { fd, mode, speed_hz, bits_per_word } = s
    let _ = sys.os_close_fd(fd)?
    Ok(())
}
