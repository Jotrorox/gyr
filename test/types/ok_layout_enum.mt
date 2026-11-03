// mote: check --layout
// A tag plus room for the largest payload.
enum Shape { Circle { r: u16 }, Rect(u8, u8), Dot }
enum Code { Ok = 0, Busy = 1, Fault = 0xff }
enum Wide { A = 0, B = 300 }
