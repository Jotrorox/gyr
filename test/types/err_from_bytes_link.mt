// mote: check
// from_bytes verifies that every link lands in the array of its target
// type around it; a link with no such array cannot be verified.
use std.bytes

struct Node wire { val: u8, next: ?&<u16> Node }

fn read(b: &[u8]) -> bool {
    // error@+1: from_bytes cannot verify Node: its link &<u16> Node has no array of Node around it to point into
    bytes.from_bytes<Node>(b).is_ok()
}
