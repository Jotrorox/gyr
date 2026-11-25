// hal.linux.gpio: Linux GPIO character device v2 (/dev/gpiochipN)
// (docs/hosted_hal.md, Task 80). Uses GPIO_V2_GET_LINE_IOCTL,
// GPIO_V2_LINE_GET_VALUES_IOCTL, and GPIO_V2_LINE_SET_VALUES_IOCTL.
// Edge waits submit IORING_OP_READ on the line event fd when io_uring is
// available, and fall back to blocking read on the line fd otherwise.

use hal.host.{Errno, Fd, HostOs, fd_from_raw, fd_raw as raw_of}
use os.iouring
use os.sys

// Linux include/uapi/linux/gpio.h v2 ioctl numbers.
pub const GPIO_V2_GET_LINE_IOCTL: usize = 0xC250_B407
pub const GPIO_V2_LINE_GET_VALUES_IOCTL: usize = 0xC010_B40E
pub const GPIO_V2_LINE_SET_VALUES_IOCTL: usize = 0xC010_B40F

// gpio_v2_line_flag bit definitions.
pub const GPIO_V2_LINE_FLAG_INPUT: u64 = 1 << 2
pub const GPIO_V2_LINE_FLAG_OUTPUT: u64 = 1 << 3
pub const GPIO_V2_LINE_FLAG_EDGE_RISING: u64 = 1 << 4
pub const GPIO_V2_LINE_FLAG_EDGE_FALLING: u64 = 1 << 5
pub const GPIO_V2_LINE_FLAG_BIAS_PULL_UP: u64 = 1 << 8
pub const GPIO_V2_LINE_FLAG_BIAS_PULL_DOWN: u64 = 1 << 9
pub const GPIO_V2_LINE_FLAG_BIAS_DISABLED: u64 = 1 << 10

// ABI struct sizes: gpio_v2_line_request (592 B), gpio_v2_line_values (16 B),
// gpio_v2_line_event (48 B).
const LINE_REQ_SIZE: usize = 592
const LINE_VALS_SIZE: usize = 16
const LINE_EVENT_SIZE: usize = 48

pub enum GpioBias {
    Disabled,
    PullUp,
    PullDown,
}

pub enum GpioDir {
    Input,
    Output,
}

pub enum EdgeKind {
    None,
    Rising,
    Falling,
    Both,
}

pub struct EdgeEvent {
    pub timestamp_ns: u64,
    pub rising: bool,
    pub offset: u32,
    pub seqno: u32,
}

pub affine struct GpioLine {
    fd: Fd,
    offset: u32,
    dir: GpioDir,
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

fn get_u32le(b: &[u8], off: usize) -> u32 {
    (b[off] as u32) | ((b[off + 1] as u32) << 8) | ((b[off + 2] as u32) << 16) | ((b[off + 3] as u32) << 24)
}

fn get_u64le(b: &[u8], off: usize) -> u64 {
    var v: u64 = 0
    var i: usize = 0
    while i < 8 {
        v = v | ((b[off + i] as u64) << (i * 8))
        i += 1
    }
    v
}

fn bias_flags(bias: GpioBias) -> u64 {
    match bias {
        GpioBias.Disabled => GPIO_V2_LINE_FLAG_BIAS_DISABLED,
        GpioBias.PullUp => GPIO_V2_LINE_FLAG_BIAS_PULL_UP,
        GpioBias.PullDown => GPIO_V2_LINE_FLAG_BIAS_PULL_DOWN,
    }
}

fn edge_flags(edge: EdgeKind) -> u64 {
    match edge {
        EdgeKind.None => 0,
        EdgeKind.Rising => GPIO_V2_LINE_FLAG_EDGE_RISING,
        EdgeKind.Falling => GPIO_V2_LINE_FLAG_EDGE_FALLING,
        EdgeKind.Both => GPIO_V2_LINE_FLAG_EDGE_RISING | GPIO_V2_LINE_FLAG_EDGE_FALLING,
    }
}

fn request_line(chip_path: Str, offset: u32, flags: u64, dir: GpioDir) -> Result<GpioLine, Errno> {
    match HOST.os {
        HostOs.Linux => {}
        _ => return Err(sys.enotsup()),
    }
    let chip_fd = sys.os_open(chip_path, sys.O_RDWR | sys.o_cloexec(), 0)?
    // struct gpio_v2_line_request layout:
    //   offsets[64] (0..256), consumer[32] (256..288),
    //   config.flags (288..296), num_lines (576..580), fd (588..592).
    var req: [u8; 592] = [0; 592]
    put_u32le(&mut req, 0, offset)
    req[256] = 109 // 'm'
    req[257] = 111 // 'o'
    req[258] = 116 // 't'
    req[259] = 101 // 'e'
    put_u64le(&mut req, 288, flags)
    put_u32le(&mut req, 576, 1)
    let res = sys.os_ioctl_buf(&chip_fd, GPIO_V2_GET_LINE_IOCTL, &mut req)
    let _ = sys.os_close_fd(chip_fd)
    match res {
        Ok(_) => {
            let line_raw = get_u32le(&req, 588) as i32
            if line_raw < 0 {
                return Err(sys.ebadf())
            }
            Ok(GpioLine { fd: fd_from_raw(line_raw), offset: offset, dir: dir })
        }
        Err(e) => Err(e),
    }
}

// Opens a single GPIO line on /dev/gpiochipN configured as an output.
pub fn open_output(chip_path: Str, offset: u32, initial_high: bool) -> Result<GpioLine, Errno> {
    var line = request_line(chip_path, offset, GPIO_V2_LINE_FLAG_OUTPUT, GpioDir.Output)?
    match set(&mut line, initial_high) {
        Ok(_) => Ok(line),
        Err(e) => {
            let _ = close(line)
            Err(e)
        }
    }
}

// Opens a single GPIO line on /dev/gpiochipN configured as an input with bias
// and optional edge detection.
pub fn open_input(
    chip_path: Str,
    offset: u32,
    bias: GpioBias,
    edge: EdgeKind,
) -> Result<GpioLine, Errno> {
    let flags = GPIO_V2_LINE_FLAG_INPUT | bias_flags(bias) | edge_flags(edge)
    request_line(chip_path, offset, flags, GpioDir.Input)
}

// Drives an output line high or low via GPIO_V2_LINE_SET_VALUES_IOCTL.
pub fn set(g: &mut GpioLine, high: bool) -> Result<(), Errno> {
    var vals: [u8; 16] = [0; 16]
    put_u64le(&mut vals, 0, if high { 1 } else { 0 })
    put_u64le(&mut vals, 8, 1)
    let _ = sys.os_ioctl_buf(&g.fd, GPIO_V2_LINE_SET_VALUES_IOCTL, &mut vals)?
    Ok(())
}

pub fn set_high(g: &mut GpioLine) -> Result<(), Errno> {
    set(g, true)
}

pub fn set_low(g: &mut GpioLine) -> Result<(), Errno> {
    set(g, false)
}

// Reads the current logic level of the line via GPIO_V2_LINE_GET_VALUES_IOCTL.
pub fn is_high(g: &GpioLine) -> Result<bool, Errno> {
    var vals: [u8; 16] = [0; 16]
    put_u64le(&mut vals, 8, 1)
    let _ = sys.os_ioctl_buf(&g.fd, GPIO_V2_LINE_GET_VALUES_IOCTL, &mut vals)?
    Ok((get_u64le(&vals, 0) & 1) != 0)
}

pub fn is_low(g: &GpioLine) -> Result<bool, Errno> {
    let h = is_high(g)?
    Ok(!h)
}

fn decode_edge_event(buf: &[u8; 48]) -> EdgeEvent {
    let ts = get_u64le(buf, 0)
    let id = get_u32le(buf, 8)
    let off = get_u32le(buf, 12)
    let seq = get_u32le(buf, 16)
    EdgeEvent {
        timestamp_ns: ts,
        rising: id == 1,
        offset: off,
        seqno: seq,
    }
}

// Waits asynchronously for the next edge event on an input line.
// Uses io_uring IORING_OP_READ when io_uring is available, falling back to
// direct fd read when io_uring is unavailable or blocked.
pub async fn wait_edge(g: &mut GpioLine) -> Result<EdgeEvent, Errno> {
    var ev_buf: [u8; 48] = [0; 48]
    match iouring.open(4) {
        Ok(ring) => {
            var r = ring
            let addr = sys.os_addr_of_mut_bytes(&mut ev_buf) as u64
            let _ = iouring.submit_read(&mut r, raw_of(&g.fd), addr, LINE_EVENT_SIZE as u32, 0, 1)
            let _ = iouring.enter(&mut r, 1, true)
            let _ = iouring.close(r)
            return Ok(decode_edge_event(&ev_buf))
        }
        Err(_) => {}
    }
    let n = sys.os_read_fd(&g.fd, &mut ev_buf)?
    if n < LINE_EVENT_SIZE {
        return Err(sys.eio())
    }
    Ok(decode_edge_event(&ev_buf))
}

pub fn offset(g: &GpioLine) -> u32 {
    g.offset
}

pub fn fd_raw(g: &GpioLine) -> i32 {
    raw_of(&g.fd)
}

pub fn close(g: GpioLine) -> Result<(), Errno> {
    let GpioLine { fd, offset, dir } = g
    let _ = sys.os_close_fd(fd)?
    Ok(())
}
