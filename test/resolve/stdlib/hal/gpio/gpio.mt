// mote: check
// A stand-in for the standard library's hal.gpio.

pub struct Pin { pub n: u8 }

pub fn pin(n: u8) -> Pin { Pin { n: n } }
