// mote: check
// A relative link is set by assignment in place (docs/bytes.md §5): the
// literal takes None, then the field is assigned where it is.
struct Node { v: i16, next: ?&<u16> Node }

fn main() {
    var pool: [Node; 2] = [Node { v: 7, next: None }; 2]
    pool[1] = Node { v: 1, next: None }
    pool[1].next = Some(&pool[0])
}
