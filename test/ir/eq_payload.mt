// mote: ir --after lower --verify
// `==` on an Option and on an enum with payloads (docs/ir.md §2,
// "Equality of aggregates"): the tags, then the shared variant's payload,
// in branches; the bool is written on both paths into one register. A
// fieldless enum compares its tags with one `eq`.
enum Cause { External, Watchdog, Trap(u16) }
enum Plain { A, B }
fn same(a: Option<u8>, b: Option<u8>) -> bool { a == b }
fn is_trap(c: Cause, w: u16) -> bool { c == Cause.Trap(w) }
fn differ(a: Plain, b: Plain) -> bool { a != b }
