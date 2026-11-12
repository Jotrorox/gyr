// mote: check
// A sequential array's capacity is in bytes (docs/enums.md §1).
enum Shape { Circle { r: u16 }, Dot }

// error@+1: an array of Shape.. is sequential: its capacity is in bytes, as in [Shape..; ..N] or [Shape..; >..]
static var four: [Shape..; 4] = []
