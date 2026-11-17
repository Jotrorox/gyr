// mote: check --std ../../../../../../../std
// The beacon's frame, shared with the host (doc.pdf's common/frame.mt,
// docs/beacon.md §2): seq, the temperature as q<8,8>, the node's name,
// 13 bytes in wire layout with no padding on every target, so to_bytes is
// a copy and a host reads the same bytes.
pub struct Sample wire {
    pub seq: u16,
    pub temp: q<8, 8>,
    pub node: [u8; ..8],
}
