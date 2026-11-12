// mote: check
enum Shape { Dot }
// error@+1: Shape.. has no size of its own: a variable-mode value lives in a sequential array ([Shape..; ..N], [Shape..; >..]) and is reached by reference (&Shape..)
struct S { s: Shape.. }
