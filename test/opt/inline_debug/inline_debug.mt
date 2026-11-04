// mote: ir -v
// With [target] opt = "debug" (mote.toml beside this file) pass inline
// does nothing (docs/passes.md §9): `tiny` has one call and would be
// copied into main with size or speed; here every call stays a call.
static var out: u8 = 0

fn tiny(x: u8) -> u8 { x +% 3 }

fn main() { out = tiny(out) }
