// mote: check --host macos-aarch64
// The high-water mark of a data stack, measured (docs/host.md §13.1, Phase
// 4 task 73): mote test --host runs these tests, each image writes the
// resident bytes of its stack when main returns (mincore over its pages),
// and mote test keeps the most, here grows's: a 4-byte length and 200 KB
// of elements from the reservation's first byte, 51 pages of 4 KiB on
// linux-aarch64 and 13 of 16 KiB on macos-aarch64. mote size --stacks of
// this root then prints it (test/host/reserve/run.sh, hwm.HOST.expected).
fn fill(n: u32) -> u32 {
    var bytes: [u8; >..] = []
    var i: u32 = 0
    while i < n {
        bytes.push(i as u8)
        i = i + 1
    }
    bytes.len() as u32
}

#[test]
fn grows() {
    assert(fill(200 * 1024) == 200 * 1024)
}

#[test]
fn stays_small() {
    assert(fill(10) == 10)
}
