// hal.linux.tty: a serial port, a tty (/dev/ttyAMA0, /dev/ttyUSB0, a
// pseudo-terminal's /dev/pts/N; docs/hal_linux.md §5.1), as a
// hal.traits.UartTx and UartRx:
//
//     var u = tty.open("/dev/ttyAMA0", 115200)?
//     await u.write(0x55)
//     let b = await u.read()
//
// open puts the line in raw mode, eight bits, no parity, one stop bit, at
// the baud rate (TCGETS, TCSETS with struct termios: asm-generic's, which
// AArch64 and x86-64 share). Reads and writes are the tty's own read(2)
// and write(2): one io_uring operation each where the wake source is
// io_uring and an executor runs, else a wait for the descriptor in the
// wake source (or on the spot without an executor) and the call.

use exec.event
use hal.host
use hal.host.{Errno, Fd}
use hal.linux
use os.sys
use os.wake
use os.wake.Interest

// The requests (asm-generic/ioctls.h).
pub const TCGETS: u64 = 0x5401
pub const TCSETS: u64 = 0x5402
pub const TCFLSH: u64 = 0x540B
pub const TIOCGPTN: u64 = 0x8004_5430
pub const TIOCSPTLCK: u64 = 0x4004_5431

// open(2)'s O_NOCTTY: the port does not become the process's terminal.
const O_NOCTTY: i32 = 0x100

// struct termios (asm-generic/termbits.h: 36 bytes).
pub struct Termios c {
    pub iflag: u32,
    pub oflag: u32,
    pub cflag: u32,
    pub lflag: u32,
    pub line: u8,
    pub cc: [u8; 19],
}

// c_cc's indices, and the flags raw mode clears and sets.
pub const VTIME: usize = 5
pub const VMIN: usize = 6
pub const IGNBRK: u32 = 0x1
pub const BRKINT: u32 = 0x2
pub const PARMRK: u32 = 0x8
pub const ISTRIP: u32 = 0x20
pub const INLCR: u32 = 0x40
pub const IGNCR: u32 = 0x80
pub const ICRNL: u32 = 0x100
pub const IXON: u32 = 0x400
pub const OPOST: u32 = 0x1
pub const ECHO: u32 = 0x8
pub const ECHONL: u32 = 0x40
pub const ICANON: u32 = 0x2
pub const ISIG: u32 = 0x1
pub const IEXTEN: u32 = 0x8000
pub const CSIZE: u32 = 0x30
pub const CS8: u32 = 0x30
pub const CSTOPB: u32 = 0x40
pub const PARENB: u32 = 0x100
pub const CREAD: u32 = 0x80
pub const CLOCAL: u32 = 0x800
pub const CBAUD: u32 = 0x100F

// A baud rate's CBAUD bits; Err(EINVAL) for one the table does not have.
pub fn baud_bits(baud: u32) -> Result<u32, Errno> {
    let b: u32 = match baud {
        9600 => 0xD,
        19200 => 0xE,
        38400 => 0xF,
        57600 => 0x1001,
        115200 => 0x1002,
        230400 => 0x1003,
        460800 => 0x1004,
        921600 => 0x1007,
        _ => return Err(Errno { code: sys.EINVAL }),
    }
    Ok(b)
}

// A port: its descriptor.
pub affine struct Uart {
    fd: Fd,
}

fn open_fd(path: &[u8]) -> Result<Fd, Errno> {
    let p = sys.cpath(path)?
    sys.open(sys.first(&p), sys.O_RDWR | O_NOCTTY, 0)
}

// The port at path in raw mode at baud, 8N1 (cfmakeraw's flags).
pub fn open(path: &[u8], baud: u32) -> Result<Uart, Errno> {
    let bits = baud_bits(baud)?
    let fd = open_fd(path)?
    var t = Termios { iflag: 0, oflag: 0, cflag: 0, lflag: 0, line: 0, cc: [0; 19] }
    var r = linux.ioctl(&fd, TCGETS, host.addr_of(&t))
    if r.is_ok() {
        t.iflag = t.iflag & ~(IGNBRK | BRKINT | PARMRK | ISTRIP | INLCR | IGNCR | ICRNL | IXON)
        t.oflag = t.oflag & ~OPOST
        t.lflag = t.lflag & ~(ECHO | ECHONL | ICANON | ISIG | IEXTEN)
        t.cflag = (t.cflag & ~(CSIZE | PARENB | CSTOPB | CBAUD)) | CS8 | CREAD | CLOCAL | bits
        t.cc[VMIN] = 1
        t.cc[VTIME] = 0
        r = linux.ioctl(&fd, TCSETS, host.addr_of(&t))
    }
    match r {
        Ok(_) => Ok(Uart { fd: fd }),
        Err(e) => {
            let _ = sys.close(fd)
            Err(e)
        }
    }
}

// A pseudo-terminal's master end (/dev/ptmx, unlocked): a Uart whose
// bytes are what a program writes to the slave, and the other way round.
// pty_name gives the slave's path ("/dev/pts/3") for open.
pub fn pty() -> Result<Uart, Errno> {
    let fd = open_fd("/dev/ptmx")?
    var unlock: i32 = 0
    match linux.ioctl(&fd, TIOCSPTLCK, host.addr_of(&unlock)) {
        Ok(_) => Ok(Uart { fd: fd }),
        Err(e) => {
            let _ = sys.close(fd)
            Err(e)
        }
    }
}

// The slave's path of the master m into path: its length.
pub fn pty_name(m: &Uart, path: &mut [u8]) -> Result<usize, Errno> {
    var n: u32 = 0
    linux.ioctl(&m.fd, TIOCGPTN, host.addr_of(&n))?
    let pre = "/dev/pts/"
    var digits: [u8; 10] = [0; 10]
    var k: usize = 0
    var v = n
    loop {
        digits[k] = 48 + (v % 10) as u8
        k += 1
        v = v / 10
        if v == 0 { break }
    }
    if pre.len() + k > path.len() {
        return Err(Errno { code: sys.EINVAL })
    }
    var i: usize = 0
    while i < pre.len() {
        path[i] = pre[i]
        i += 1
    }
    while k > 0 {
        k -= 1
        path[i] = digits[k]
        i += 1
    }
    Ok(i)
}

// Writes all of data.
pub async fn write_all(u: &mut Uart, data: &[u8]) -> Result<(), Errno> {
    var at: usize = 0
    while at < data.len() {
        if host.wake_ring() {
            if event.executor() {
                at += await wake.write(&u.fd, &data[at..data.len()], wake.AT_POSITION)?
                continue
            }
        }
        match sys.write(&u.fd, &data[at..data.len()]) {
            Ok(n) => { at += n }
            Err(e) => {
                if e.code != sys.EINTR && e.code != sys.EAGAIN {
                    return Err(e)
                }
                await wake.ready(&u.fd, Interest.Write)?
            }
        }
    }
    Ok(())
}

// Reads what has come, at least one byte, at most buf.len(): Ok(0) when
// the other end is gone (a pty's master closed: EIO).
pub async fn read_some(u: &mut Uart, buf: &mut [u8]) -> Result<usize, Errno> {
    if buf.len() == 0 {
        return Ok(0)
    }
    loop {
        if host.wake_ring() {
            if event.executor() {
                return match await wake.read(&u.fd, buf, wake.AT_POSITION) {
                    Ok(n) => Ok(n),
                    Err(e) => if e.code == 5 { Ok(0) } else { Err(e) },
                }
            }
        }
        await wake.ready(&u.fd, Interest.Read)?
        match sys.read(&u.fd, buf) {
            Err(e) => {
                if e.code == 5 {
                    return Ok(0)
                }
                if e.code != sys.EINTR && e.code != sys.EAGAIN {
                    return Err(e)
                }
            }
            Ok(n) => return Ok(n),
        }
    }
}

// hal.traits.UartTx: one byte (an error is dropped, as a part's register
// store has none).
pub async fn write(u: &mut Uart, b: u8) {
    let one: [u8; 1] = [b]
    let _ = await write_all(u, &one)
}

// hal.traits.UartRx: the next byte; 0 when the port fails or its other
// end is gone (read_some says which).
pub async fn read(u: &mut Uart) -> u8 {
    var one: [u8; 1] = [0]
    match await read_some(u, &mut one) {
        Ok(n) => if n == 1 { one[0] } else { 0 },
        Err(_) => 0,
    }
}

// The closer.
pub fn close(u: Uart) {
    let Uart { fd: fd } = u
    wake.disarm(&fd)
    let _ = sys.close(fd)
}
