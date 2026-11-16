// mote: check
// A slice crosses as a { data, len } pair only as a parameter
// (docs/cabi.md §2).
extern "C" {
    // error@+1: extern "C" fn name returns &[u8], which has no C representation: a slice crosses as a { data, len } pair only as a parameter; pass a pointer and a length
    fn name() -> &[u8]
}
