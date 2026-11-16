// mote: check
// A Mote CRC-32 exported to C (docs/export.md): built with mote build
// --lib by test/export/run.sh for the rp2040 and the rp2350, linked into
// the C program c/blink.c. The table is a flash static (.rodata), the
// count of calls a RAM static with a value (.data), the last result one
// without (.bss).
struct Pair c {
    lo: u16,
    hi: u32,
}

static TABLE: [u32; 16] in flash = [
    0x00000000, 0x1DB71064, 0x3B6E20C8, 0x26D930AC, 0x76DC4190, 0x6B6B51F4, 0x4DB26158,
    0x5005713C, 0xEDB88320, 0xF00F9344, 0xD6D6A3E8, 0xCB61B38C, 0x9B64C2B0, 0x86D3D2D4,
    0xA00AE278, 0xBDBDF21C,
]
static var calls: u32 = 1000
static var last: u32 = 0

fn update(crc: u32, data: &[u8]) -> u32 {
    var c = crc
    for b in data {
        c = c ^ (b as u32)
        c = (c >> 4) ^ TABLE[(c & 15) as usize]
        c = (c >> 4) ^ TABLE[(c & 15) as usize]
    }
    c
}

// The CRC-32 (IEEE 802.3) of data: 0xCBF43926 for "123456789".
pub extern "C" fn mote_crc32(data: &[u8]) -> u32 {
    calls = calls +% 1
    last = update(0xFFFFFFFF, data) ^ 0xFFFFFFFF
    last
}

// How often mote_crc32 ran, and its last result.
pub extern "C" fn mote_crc32_calls() -> u32 { calls - 1000 }

pub extern "C" fn mote_crc32_last() -> u32 { last }

// A u8 result and arguments: the AAPCS's extension.
pub extern "C" fn mote_add8(a: u8, b: u8) -> u8 { a +% b }

// A c struct by value, in r0..r1 back through the result address.
pub extern "C" fn mote_split(v: u32) -> Pair {
    Pair { lo: v as u16, hi: v >> 16 }
}

// A checked division: a divisor of 0 is the trap hook's code 2.
pub extern "C" fn mote_div(a: u32, b: u32) -> u32 { a / b }
