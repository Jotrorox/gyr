// mote: check --layout
// Relative links are as wide as their offset: the tree node is 4 bytes.
struct Node { key: i16, left: ?&<u8> Node, right: ?&<u8> Node }
