// mote: check
enum Shape { Dot }
// error@+1: variable-mode enums are not in Phase 1; use the fixed mode
struct S { s: Shape.. }
