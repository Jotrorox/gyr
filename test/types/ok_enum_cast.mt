// mote: check
// An enum without payloads converts to its value with `as`.
enum Code { Ok = 0, Busy = 1, Fault = 0xff }
fn code(c: Code) -> u8 { c as u8 }
