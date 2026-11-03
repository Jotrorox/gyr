// mote: check
// A stand-in for drivers/sht40, found by `use sht40`.

pub struct Dev { addr: u8 }

pub enum Error { Nack, Crc }
