// mote: check
// Option fields may be left out of a literal; they start as None.
struct Node { key: i16, left: ?&<u8> Node, right: ?&<u8> Node }
fn leaf(k: i16) -> Node { Node { key: k } }
