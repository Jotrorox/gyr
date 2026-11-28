// os.env on Windows (docs/windows.md §5.6): a Windows process gets one
// command line (GetCommandLineW), not an argv, and its environment from
// GetEnvironmentVariableW. The arguments are the command line split as
// CommandLineToArgvW and the C runtime split it — argument 0 up to the
// next quote if it starts with one, else up to a blank; then blanks
// separate, a quote opens or closes a quoted stretch (two quotes in one
// give a quote), 2n backslashes before a quote are n backslashes and the
// quote counts, 2n + 1 are n and a quote that is text, and other
// backslashes are text — once, at the first call, into UTF-8 in statics.
// The names are env.mt's.

use hal.host

// The arguments, each UTF-8 and a NUL, and where each starts.
const BYTES_MAX: usize = 98304
const ARGS_MAX: usize = 1024

static var BYTES: [u8; 98304] = [0; 98304]
static var START: [u32; 1025] = [0; 1025]
static var COUNT: usize = 0
static var SPLIT: bool = false

// The command line's UTF-16 code unit at p + 2i.
fn unit(p: usize, i: usize) -> u32 { host.mem_u8(p + 2 * i) as u32 | (host.mem_u8(p + 2 * i + 1) as u32) << 8 }

// Code point c appended to BYTES as UTF-8 (a lone surrogate as U+FFFD).
fn put(at: usize, c: u32) -> usize {
    var o = at
    if o + 4 >= BYTES_MAX {
        return o
    }
    if c < 0x80 {
        BYTES[o] = c as u8
        o += 1
    } else if c < 0x800 {
        BYTES[o] = (0xC0 | (c >> 6)) as u8
        BYTES[o + 1] = (0x80 | (c & 0x3F)) as u8
        o += 2
    } else if c < 0x10000 {
        BYTES[o] = (0xE0 | (c >> 12)) as u8
        BYTES[o + 1] = (0x80 | ((c >> 6) & 0x3F)) as u8
        BYTES[o + 2] = (0x80 | (c & 0x3F)) as u8
        o += 3
    } else {
        BYTES[o] = (0xF0 | (c >> 18)) as u8
        BYTES[o + 1] = (0x80 | ((c >> 12) & 0x3F)) as u8
        BYTES[o + 2] = (0x80 | ((c >> 6) & 0x3F)) as u8
        BYTES[o + 3] = (0x80 | (c & 0x3F)) as u8
        o += 4
    }
    o
}

// The code point at unit i (a surrogate pair's two units as one), and the
// units it took.
fn point(p: usize, i: usize) -> u32 {
    let u = unit(p, i)
    if u >= 0xD800 && u < 0xDC00 {
        let v = unit(p, i + 1)
        if v >= 0xDC00 && v < 0xE000 {
            return 0x10000 + ((u - 0xD800) << 10) + (v - 0xDC00)
        }
        return 0xFFFD
    }
    if u >= 0xDC00 && u < 0xE000 {
        return 0xFFFD
    }
    u
}

fn width(c: u32) -> usize { if c >= 0x10000 { 2 } else { 1 } }

fn blank(u: u32) -> bool { u == 32 || u == 9 }

fn begin_arg(o: usize) {
    if COUNT < ARGS_MAX {
        START[COUNT] = o as u32
        COUNT += 1
    }
}

fn end_arg(o: usize) -> usize {
    if o < BYTES_MAX {
        BYTES[o] = 0
        return o + 1
    }
    o
}

fn split() {
    if SPLIT {
        return
    }
    SPLIT = true
    let p = sys_GetCommandLineW()
    if p == 0 {
        return
    }
    var i: usize = 0
    var o: usize = 0
    // argument 0
    begin_arg(o)
    if unit(p, 0) == 34 {
        i = 1
        while unit(p, i) != 0 && unit(p, i) != 34 {
            let c = point(p, i)
            o = put(o, c)
            i += width(c)
        }
        if unit(p, i) == 34 {
            i += 1
        }
    } else {
        while unit(p, i) != 0 && !blank(unit(p, i)) {
            let c = point(p, i)
            o = put(o, c)
            i += width(c)
        }
    }
    o = end_arg(o)
    // the rest
    loop {
        while blank(unit(p, i)) {
            i += 1
        }
        if unit(p, i) == 0 {
            return
        }
        begin_arg(o)
        var quoted = false
        loop {
            let u = unit(p, i)
            if u == 0 || (!quoted && blank(u)) {
                break
            }
            if u == 92 {
                var bs: usize = 0
                while unit(p, i) == 92 {
                    bs += 1
                    i += 1
                }
                if unit(p, i) == 34 {
                    var k: usize = 0
                    while k < bs / 2 {
                        o = put(o, 92)
                        k += 1
                    }
                    if bs % 2 == 1 {
                        o = put(o, 34)
                        i += 1
                    }
                } else {
                    var k: usize = 0
                    while k < bs {
                        o = put(o, 92)
                        k += 1
                    }
                }
                continue
            }
            if u == 34 {
                if quoted && unit(p, i + 1) == 34 {
                    o = put(o, 34)   // "" inside quotes: a quote
                    i += 2
                    continue
                }
                quoted = !quoted
                i += 1
                continue
            }
            let c = point(p, i)
            o = put(o, c)
            i += width(c)
        }
        o = end_arg(o)
    }
}

// The number of arguments, the program's name (argument 0) included.
pub fn count() -> usize {
    split()
    COUNT
}

fn c_len(at: usize) -> usize {
    var n: usize = 0
    while at + n < BYTES_MAX && BYTES[at + n] != 0 {
        n += 1
    }
    n
}

// Argument i, copied into buf: Some(the bytes copied, buf[0..n]), or None
// past the last. An argument longer than buf is cut (arg_len says).
pub fn arg(i: usize, buf: &mut [u8]) -> Option<usize> {
    if i >= count() {
        return None
    }
    let at = START[i] as usize
    let n = c_len(at)
    var k: usize = 0
    while k < n && k < buf.len() {
        buf[k] = BYTES[at + k]
        k += 1
    }
    Some(k)
}

// The length of argument i, or None past the last.
pub fn arg_len(i: usize) -> Option<usize> {
    if i >= count() {
        return None
    }
    Some(c_len(START[i] as usize))
}

// get(name, buf): the value of the environment variable name, copied
// into buf and cut to it: Some(the bytes copied), or None when it is not
// set.
pub fn get(name: &[u8], buf: &mut [u8]) -> Option<usize> {
    var n8: [u8; 512] = [0; 512]
    if name.len() >= 512 {
        return None
    }
    var i: usize = 0
    while i < name.len() {
        n8[i] = name[i]
        i += 1
    }
    var wn: [u16; 512] = [0; 512]
    if sys_MultiByteToWideChar(65001, 0, host.addr_of(&n8), -1, host.addr_of(&wn), 512) <= 0 {
        return None
    }
    var wv: [u16; 4096] = [0; 4096]
    sys_SetLastError(0)
    let r = sys_GetEnvironmentVariableW(&wn[0], &mut wv, 4096)
    if r == 0 && sys_GetLastError() == 203 {   // ERROR_ENVVAR_NOT_FOUND
        return None
    }
    if r >= 4096 {
        return None   // longer than 4095 units: not read
    }
    var v8: [u8; 12288] = [0; 12288]
    let m = sys_WideCharToMultiByte(65001, 0, host.addr_of(&wv), -1, host.addr_of(&v8), 12288, 0, 0)
    if m <= 0 {
        return Some(0)
    }
    var k: usize = 0
    while k < (m - 1) as usize && k < buf.len() {
        buf[k] = v8[k]
        k += 1
    }
    Some(k)
}

// No envp on Windows: a child started by os.process gets this program's
// environment (CreateProcessW with none given).
pub fn envp() -> usize { 0 }

pub struct Args {
    at: usize,
}

pub fn args() -> Args { Args { at: 0 } }

// The next argument, copied into buf and cut to it: Some(the bytes
// copied), or None after the last.
pub fn next(a: &mut Args, buf: &mut [u8]) -> Option<usize> {
    let r = arg(a.at, buf)
    if r.is_some() {
        a.at += 1
    }
    r
}
