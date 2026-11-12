// mote: check
// #[format] marks std.fmt's log levels; a program cannot declare one.
#[format]
fn note(x: u8) {} // error@+0: #[format] is for std.fmt's log levels; fn note is not in the standard library

fn main() -> u8 { 0 }
