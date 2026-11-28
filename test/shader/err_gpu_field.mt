// mote: check
// The type checker refuses a gpu struct field a GPU buffer does not hold (docs/shader.md §3, §4).

struct Item gpu { v: f32, n: u32 }
struct Frame gpu { k: f32, count: u32 }
struct Plain { k: f32 }

struct Flags gpu { on: bool, n: u8 } // error@+0: field 'on' of gpu struct 'Flags' has type bool, which a GPU buffer does not hold: use u32 (docs/shader.md §3.2) // error@+0: field 'n' of gpu struct 'Flags' has type u8, which a GPU buffer does not hold (an integer of another width than 32 bits; docs/shader.md §3.2)

fn main() {}
