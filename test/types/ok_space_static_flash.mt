// mote: check
// Statics placed in flash are read like any other.
static GREETING: [u8; 5] in flash = "hello"
fn first() -> u8 { GREETING[0] }
fn view() -> &flash [u8] { &GREETING }
