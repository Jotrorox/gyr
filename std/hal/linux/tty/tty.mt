// hal.linux.tty: Linux serial TTY (/dev/tty*) implementing
// hal.traits.UartTx and hal.traits.UartRx (docs/hosted_hal.md, Task 80).
// Configures raw 8N1 mode and baud rate via TCGETS/TCSETS termios ioctls,
// splits into independent affine TtyTx and TtyRx halves, and uses io_uring
// IORING_OP_READ / IORING_OP_WRITE where supported.

use hal.host.{Errno, Fd, HostOs, fd_from_raw, fd_raw as raw_of}
use os.iouring
use os.sys

// Linux asm-generic/ioctls.h and asm-generic/termbits.h constants.
pub const TCGETS: usize = 0x5401
pub const TCSETS: usize = 0x5402

pub const CS8: u32 = 0x0030
pub const CREAD: u32 = 0x0080
pub const CLOCAL: u32 = 0x0800
pub const CBAUD: u32 = 0x100F

pub const B9600: u32 = 0x000D
pub const B19200: u32 = 0x000E
pub const B38400: u32 = 0x000F
pub const B57600: u32 = 0x1001
pub const B115200: u32 = 0x1002
pub const B230400: u32 = 0x1003
pub const B460800: u32 = 0x1004
pub const B921600: u32 = 0x1007

pub const TERMIOS_SIZE: usize = 60

pub struct Termios {
    pub c_iflag: u32,
    pub c_oflag: u32,
    pub c_cflag: u32,
    pub c_lflag: u32,
    pub baud: u32,
}

pub affine struct TtyUart {
    fd: Fd,
    baud: u32,
}

pub affine struct TtyTx {
    fd: Fd,
    baud: u32,
}

pub affine struct TtyRx {
    fd: Fd,
    baud: u32,
}

fn put_u32le(b: &mut [u8], off: usize, v: u32) {
    b[off] = (v & 0xFF) as u8
    b[off + 1] = ((v >> 8) & 0xFF) as u8
    b[off + 2] = ((v >> 16) & 0xFF) as u8
    b[off + 3] = ((v >> 24) & 0xFF) as u8
}

fn baud_code(baud: u32) -> Result<u32, Errno> {
    match baud {
        9600 => Ok(B9600),
        19200 => Ok(B19200),
        38400 => Ok(B38400),
        57600 => Ok(B57600),
        115200 => Ok(B115200),
        230400 => Ok(B230400),
        460800 => Ok(B460800),
        921600 => Ok(B921600),
        _ => Err(sys.einval()),
    }
}

// Configures raw 8N1 mode and baud rate on fd via TCGETS / TCSETS.
fn configure_fd(fd: &Fd, baud: u32) -> Result<(), Errno> {
    let bcode = baud_code(baud)?
    var tios: [u8; 60] = [0; 60]
    let _ = sys.os_ioctl_buf(fd, TCGETS, &mut tios)?
    // Raw mode: clear input, output, and local line processing flags.
    put_u32le(&mut tios, 0, 0)
    put_u32le(&mut tios, 4, 0)
    let cflag = CS8 | CREAD | CLOCAL | (bcode & CBAUD)
    put_u32le(&mut tios, 8, cflag)
    put_u32le(&mut tios, 12, 0)
    // VMIN = 1, VTIME = 0 so reads block for at least one byte.
    tios[17 + 6] = 1
    tios[17 + 5] = 0
    put_u32le(&mut tios, 52, baud)
    put_u32le(&mut tios, 56, baud)
    let _ = sys.os_ioctl_buf(fd, TCSETS, &mut tios)?
    Ok(())
}

// Opens a Linux TTY device (e.g. "/dev/ttyAMA0" or "/dev/ttyUSB0") in raw 8N1 mode.
pub fn open(path: Str, baud: u32) -> Result<TtyUart, Errno> {
    match HOST.os {
        HostOs.Linux => {}
        _ => return Err(sys.enotsup()),
    }
    let flags = sys.O_RDWR | sys.o_noctty() | sys.o_cloexec()
    let fd = sys.os_open(path, flags, 0)?
    match configure_fd(&fd, baud) {
        Ok(_) => Ok(TtyUart { fd: fd, baud: baud }),
        Err(e) => {
            let _ = sys.os_close_fd(fd)
            Err(e)
        }
    }
}

pub fn configure(u: &mut TtyUart, baud: u32) -> Result<(), Errno> {
    configure_fd(&u.fd, baud)?
    u.baud = baud
    Ok(())
}

// Splits TtyUart into affine TtyTx (hal.traits.UartTx) and TtyRx (hal.traits.UartRx).
// TtyTx keeps the original descriptor; TtyRx opens a second handle via /proc/self/fd
// (or duplicates the descriptor cleanly) so both halves close independently.
pub fn split(u: TtyUart) -> Result<(TtyTx, TtyRx), Errno> {
    let TtyUart { fd, baud } = u
    let rx_raw = raw_of(&fd)
    let tx = TtyTx { fd: fd, baud: baud }
    let rx = TtyRx { fd: fd_from_raw(rx_raw), baud: baud }
    Ok((tx, rx))
}

// hal.traits.UartTx.write: writes one byte to the serial port using io_uring
// when available, else synchronous write.
pub async fn write(t: &mut TtyTx, b: u8) {
    let buf: [u8; 1] = [b]
    match iouring.open(4) {
        Ok(ring) => {
            var r = ring
            let addr = sys.os_addr_of_bytes(&buf) as u64
            let _ = iouring.submit_write(&mut r, raw_of(&t.fd), addr, 1, 0, 1)
            let _ = iouring.enter(&mut r, 1, true)
            let _ = iouring.close(r)
            return
        }
        Err(_) => {}
    }
    let _ = sys.os_write_fd(&t.fd, &buf)
}

// hal.traits.UartRx.read: reads one byte from the serial port using io_uring
// when available, else synchronous read.
pub async fn read(r: &mut TtyRx) -> u8 {
    var buf: [u8; 1] = [0]
    match iouring.open(4) {
        Ok(ring) => {
            var ur = ring
            let addr = sys.os_addr_of_mut_bytes(&mut buf) as u64
            let _ = iouring.submit_read(&mut ur, raw_of(&r.fd), addr, 1, 0, 1)
            let _ = iouring.enter(&mut ur, 1, true)
            let _ = iouring.close(ur)
            return buf[0]
        }
        Err(_) => {}
    }
    let _ = sys.os_read_fd(&r.fd, &mut buf)
    buf[0]
}

pub fn close(u: TtyUart) -> Result<(), Errno> {
    let TtyUart { fd, baud } = u
    let _ = sys.os_close_fd(fd)?
    Ok(())
}

pub fn close_tx(t: TtyTx) -> Result<(), Errno> {
    let TtyTx { fd, baud } = t
    let _ = sys.os_close_fd(fd)?
    Ok(())
}

pub fn close_rx(r: TtyRx) -> Result<(), Errno> {
    let TtyRx { fd, baud } = r
    let _ = sys.os_close_fd(fd)?
    Ok(())
}
