// mote: check
// Every payload of the variable mode is stored as its bytes
// (docs/enums.md §2): a usize depends on the target.
enum Item { Count(usize), Empty }

// error@+1: Item.. stores each payload as its bytes, and field 0 of Item.Count (usize) cannot be: usize depends on the target
static var items: [Item..; ..16] = []
