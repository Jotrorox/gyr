// mote: check --host windows-x86_64
// A Mote DLL (docs/windows.md §3.4): built with mote build --lib --host
// windows-x86_64 -o winlib.dll by test/windows/lib.sh, called by
// use/src/main.mt (a Mote image that imports it) and from PowerShell
// (Add-Type's P/Invoke). Each export is reached through its Win64 thunk
// (§2.2), and its signatures cover what the thunk moves: eight arguments,
// floats in xmm registers and on the stack, a 12-byte struct passed and
// returned by address, a 32-byte one, an 8-byte one in a register, a slice
// that straddles r9 and the stack, a growing array (the data stacks the
// first call reserves) and a trap.
struct Pair c {
    lo: u16,
    hi: u32,
}

struct Big c {
    a: u32,
    b: u32,
    c: u32,
}

struct Huge c {
    w: u64,
    x: u64,
    y: u64,
    z: u64,
}

static TABLE: [u32; 16] in flash = [
    0x00000000, 0x1DB71064, 0x3B6E20C8, 0x26D930AC, 0x76DC4190, 0x6B6B51F4, 0x4DB26158,
    0x5005713C, 0xEDB88320, 0xF00F9344, 0xD6D6A3E8, 0xCB61B38C, 0x9B64C2B0, 0x86D3D2D4,
    0xA00AE278, 0xBDBDF21C,
]
static var calls: u32 = 0

// The CRC-32 (IEEE 802.3) of data: 0xCBF43926 for "123456789".
pub extern "C" fn mote_crc32(data: &[u8]) -> u32 {
    calls = calls +% 1
    var c: u32 = 0xFFFFFFFF
    for b in data {
        c = c ^ (b as u32)
        c = (c >> 4) ^ TABLE[(c & 15) as usize]
        c = (c >> 4) ^ TABLE[(c & 15) as usize]
    }
    c ^ 0xFFFFFFFF
}

pub extern "C" fn mote_calls() -> u32 { calls }

// Eight arguments: a to d in rcx, rdx, r8, r9; e (a double) and f (a
// float) in the fifth and sixth slots on the stack, g and h after them.
pub extern "C" fn mote_mix(a: u8, b: i16, c: u32, d: u64, e: f64, f: f32, g: i32, h: u64) -> f64 {
    let ints = (a as f64) + (b as f64) * 10.0 + (c as f64) * 100.0 + (d as f64) * 1000.0
    ints + e + (f as f64) + (g as f64) + (h as f64) * 0.5
}

// Floats in the first slots: xmm0, the second slot's rdx, xmm2.
pub extern "C" fn mote_scale(x: f64, n: u32, y: f32) -> f32 { ((x * (n as f64)) as f32) + y }

pub extern "C" fn mote_split(v: u32) -> Pair { Pair { lo: v as u16, hi: v >> 16 } }

pub extern "C" fn mote_join(p: Pair) -> u32 { (p.hi << 16) | (p.lo as u32) }

pub extern "C" fn mote_big(v: u32) -> Big { Big { a: v, b: v * 2, c: v * 3 } }

pub extern "C" fn mote_sum3(p: Big) -> u32 { p.a + p.b + p.c }

pub extern "C" fn mote_huge(v: u64) -> Huge { Huge { w: v, x: v + 1, y: v + 2, z: v + 3 } }

pub extern "C" fn mote_huge_sum(h: Huge) -> u64 { h.w + h.x + h.y + h.z }

// A slice in the fourth and fifth slots: its pointer in r9, its length on the stack.
pub extern "C" fn mote_span(a: u32, b: u32, c: u32, data: &[u8]) -> u32 {
    var s = a + b + c
    for x in data { s = s + x as u32 }
    s
}

// The sum of the squares below n, through a growing array.
pub extern "C" fn mote_sum_squares(n: u32) -> u64 {
    var xs: [u64; >..] = []
    for i in 0..n { xs.push((i as u64) * (i as u64)) }
    var s: u64 = 0
    for x in xs { s = s + x }
    s
}

// A checked division: a divisor of 0 ends the process as a trap.
pub extern "C" fn mote_div(a: u32, b: u32) -> u32 { a / b }
