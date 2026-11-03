// mote: check --layout
// Generic structs are laid out per instantiation, not declared alone.
struct G<T> { x: T, n: u8 }
struct UseG { g: G<u16> }
