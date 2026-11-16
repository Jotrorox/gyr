// mote: cparse
// A flexible array member (C11 6.7.2.1p18) adds nothing to the size but
// its alignment's padding; GNU's [0] is the same.
struct flex { int n; char data[]; };
struct flex_aligned { char n; long long data[]; };
struct flex_zero { int n; char data[0]; };
struct flex_struct { short n; struct { int a; char b; } items[]; };
struct flex_only_gnu { int data[]; };
