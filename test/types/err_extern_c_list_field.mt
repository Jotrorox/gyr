// mote: check
// A c struct that reaches itself through a pointer is checked once, and a
// field that does not cross is named however deep (docs/cabi.md §2).
enum Kind { A, B }
struct Node c {
    next: *mut Node,
    kind: Kind,
}
extern "C" {
    // error@+1: parameter 'n' of extern "C" fn push has type *mut Node, which has no C representation: field 'kind' of struct Node has type Kind: an enum has Mote's layout, and a C enum's size is the compiler's choice; pass its integer
    fn push(n: *mut Node)
}
