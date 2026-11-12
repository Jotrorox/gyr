// mote: check
// A static sequential array starts empty (docs/enums.md §3).
enum Shape { Circle { r: u16 }, Dot }

// error@+1: a static or constant sequential array starts empty ([]) and is filled at run time
static var shapes: [Shape..; ..16] = [Shape.Dot]
