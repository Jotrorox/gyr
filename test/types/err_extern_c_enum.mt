// mote: check
// An enum has no C representation (docs/cabi.md §2): a C enum's size is
// the C compiler's choice. The parameter is refused at the declaration.
enum Mode { Fast, Slow }
extern "C" {
    // error@+1: parameter 'm' of extern "C" fn set_mode has type Mode, which has no C representation: an enum has Mote's layout, and a C enum's size is the compiler's choice; pass its integer
    fn set_mode(m: Mode)
}
