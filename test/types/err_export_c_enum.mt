// mote: check
// An export's signature crosses (docs/export.md §1, docs/cabi.md §2).
enum Mode { slow, fast }
// error@+1: parameter 'm' of pub extern "C" fn mote_set has type Mode, which has no C representation: an enum has Mote's layout, and a C enum's size is the compiler's choice; pass its integer
pub extern "C" fn mote_set(m: Mode) {}
