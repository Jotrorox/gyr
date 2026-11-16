// mote: check
// A struct crosses only with layout c (docs/cabi.md §2).
struct P { a: u8, b: u32 }
extern "C" {
    // error@+1: extern "C" fn get returns P, which has no C representation: struct P has Mote's own layout, not c
    fn get() -> P
}
