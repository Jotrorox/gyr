// hal.linux: the hosted HAL on a Linux host (docs/hal_linux.md, Phase 4
// task 80). hal.traits implemented over the kernel's character devices, so
// a driver written against them (the SHT40's, which requires only
// hal.I2cBus) builds for linux-aarch64 unchanged:
//
//     hal.linux.gpio   Output and Input over /dev/gpiochipN (GPIO v2 ioctls)
//     hal.linux.i2c    Bus over /dev/i2c-N (I2C_RDWR; I2C_SMBUS where the
//                      adapter speaks only SMBus)
//     hal.linux.spi    Dev over /dev/spidevX.Y (SPI_IOC_MESSAGE)
//     hal.linux.tty    Uart over a tty (termios), UartTx and UartRx
//
// This module holds what they share: the ioctl call, asm-generic's ioctl
// numbers, the path of a device, and the trait Ioctl through which a bus
// makes the ioctls that wait for it: Spot's on the spot, hal.linux.offload's
// Offload on a thread of their own.
// A read or a write the kernel can submit (a line's events, a tty's bytes)
// is one io_uring operation where the wake source is io_uring and an
// executor runs (os.wake, docs/os.md §3.4); an ioctl cannot be submitted
// (no character device here implements io_uring's URING_CMD), so one that
// waits for a bus (I2C_RDWR, I2C_SMBUS, SPI_IOC_MESSAGE) runs on a thread
// of its own through thread.blocking (docs/threads.md §5.2) while the
// executor runs its other tasks. Without an executor (a plain fn main,
// `.block()`) every call is made on the spot.
//
// The ioctl numbers and the structs' layouts are the kernel's uapi headers'
// on the lp64 ABI (test/hal_linux/uapi.c prints them from the headers;
// test/hal_linux/layout.mt prints them from this HAL; the suite compares).

use hal.host.{Errno, Fd}
use os.sys

// asm-generic/ioctl.h: _IOC(dir, type, nr, size), the same on AArch64 and
// x86-64: nr in bits 0-7, type in 8-15, the argument's size in 16-29, the
// direction in 30-31 (IOC_WRITE: the kernel reads the argument; IOC_READ:
// it writes it).
pub const IOC_NONE: u64 = 0
pub const IOC_WRITE: u64 = 1
pub const IOC_READ: u64 = 2

pub fn ioc(dir: u64, kind: u8, nr: u8, size: u64) -> u64 {
    dir << 30 | size << 16 | (kind as u64) << 8 | nr as u64
}

// The device at path (a Mote text), opened read-write and close-on-exec.
pub fn open(path: &[u8]) -> Result<Fd, Errno> {
    let p = sys.cpath(path)?
    sys.open(sys.first(&p), sys.O_RDWR, 0)
}

// ioctl(fd, req, arg) on the spot, made again when a signal interrupted
// it: what it gave (most requests 0; I2C_RDWR the messages done).
pub fn ioctl(fd: &Fd, req: u64, arg: usize) -> Result<i32, Errno> {
    loop {
        match sys_ioctl(fd, req, arg) {
            Ok(r) => return Ok(r),
            Err(e) => if e.code == sys.EINTR { continue } else { return Err(e) },
        }
    }
}

// ---- how a bus makes the ioctls that wait for it ----------------------------------

// A bus's transactions are written once, generic over this: the ioctl of
// a request that waits for the bus. Offload (hal.linux.offload) runs it on
// a thread of its own when an executor runs, the task parked meanwhile;
// Spot makes it on the spot, so a transaction never suspends and a driver
// that blocks on its bus (`.block()`, as the SHT40's does) may use it in a
// program that runs an executor (docs/hal_linux.md §2.2).
pub trait Ioctl {
    async fn call(&mut self, fd: &Fd, req: u64, arg: usize) -> Result<i32, Errno>
}

pub struct Spot {
    n: u8,
}

pub fn spot() -> Spot { Spot { n: 0 } }

pub async fn call(s: &mut Spot, fd: &Fd, req: u64, arg: usize) -> Result<i32, Errno> { ioctl(fd, req, arg) }
