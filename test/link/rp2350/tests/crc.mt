// mote: test
// A C crc32 from an archive (docs/cabi.md §10, docs/link.md §9): the
// fixture libcrc.a, built once by test/link/fixtures/build.sh for this
// part's core. crc32 needs crc32_update from another member, a word of
// .data and one of .bss; the slice crosses as a { data, len } pair. The
// check value of the CRC-32 of "123456789" is 0xCBF43926.
extern "C" {
    fn crc32(data: &[u8]) -> u32
    fn crc32_calls() -> u32
}

#[test]
fn check_value() {
    let s: [u8; 9] = [0x31, 0x32, 0x33, 0x34, 0x35, 0x36, 0x37, 0x38, 0x39]
    assert(crc32(&s) == 0xCBF43926)
    assert(crc32_calls() == 1)
}
