// mote: check
// A struct literal takes None for a relative link (docs/bytes.md §5): its
// displacement depends on where the field is. A ?&Node value once went
// through and was stored as if it were the displacement (Phase 4 task 71's
// sexp port read garbage and faulted).
struct Node { v: i16, next: ?&<u16> Node }

fn main() {
    var pool: [Node; 2] = [Node { v: 7, next: None }; 2]
    let first: ?&Node = Some(&pool[0])
    pool[1] = Node { v: 1, next: first } // error@+0: field 'next' is a relative link: a literal takes None for it, and the link is set by assignment in place, where its displacement is known (docs/bytes.md §5)
}
