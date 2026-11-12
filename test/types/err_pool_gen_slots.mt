// mote: check
// A generational link is two bytes, the slot's number and its generation
// (docs/bytes.md §5.2), so a Pool(T, N, gen) has at most 255 slots.
struct Node { key: i16 }
// error@+1: Pool(T, N, gen) has at most 255 slots: its links are the slot's number in one byte and its generation in a second
static pool: Pool(Node, 300, gen) = Pool.new()
