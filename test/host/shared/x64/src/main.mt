// mote: size --host linux-x86_64
// zlib's crc32 imported on linux-x86_64 (docs/host.md §19): the x86-64
// backend calls through the GOT, the writer's R_X86_64_GLOB_DAT fills it.
use c.zlib

static NUMS: [u8; 9] = [0x31, 0x32, 0x33, 0x34, 0x35, 0x36, 0x37, 0x38, 0x39]

fn main() -> u8 {
    let c = zlib.crc32(0, &NUMS[0], 9)
    if c == 0xCBF43926 { 0 } else { 1 }
}
