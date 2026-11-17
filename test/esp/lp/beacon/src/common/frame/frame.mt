// mote: check
// A sample as it goes over the air and over the wire (doc.pdf's
// common/frame.mt): seq: u16, temp: q<8,8>, node: [u8; ..8], 13 bytes
// with no padding on every target, flat, so it crosses cores in a
// sync.Spsc by copy.
pub struct Sample {
    pub seq: u16,
    pub temp: q<8, 8>,
    pub node: [u8; ..8],
}
