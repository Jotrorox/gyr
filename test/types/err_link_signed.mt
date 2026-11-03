// mote: check
// error@+1: a relative link is stored as an unsigned integer, not i8
struct Node { next: ?&<i8> Node }
