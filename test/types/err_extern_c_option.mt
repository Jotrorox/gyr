// mote: check
// Of the Options only ?&T crosses, as a pointer that may be null
// (docs/cabi.md §2).
extern "C" {
    // error@+1: parameter 'v' of extern "C" fn put has type Option<u8>, which has no C representation: an Option has Mote's layout; only ?&T crosses, as a pointer that may be null
    fn put(v: ?u8)
}
