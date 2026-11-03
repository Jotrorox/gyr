// mote: check
// A module for err_private_field: Reading.raw is not pub.

pub struct Reading { raw: u16, pub celsius: i16 }

pub fn read() -> Reading { Reading { raw: 0, celsius: 21 } }
