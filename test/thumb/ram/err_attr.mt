// mote: check
// #[ram] places a function's code in SRAM (docs/thumb.md §15), so it goes
// on a fn with code that runs on the part, and takes no arguments.

// error@+1: #[ram] takes no arguments
#[ram(true)]
fn fast() {}

// error@+1: #[ram] on a #[comptime] fn: it runs in the compiler, so it has no code on the part to place in SRAM
#[ram]
#[comptime]
fn table_size() -> u32 { 4 }

// error@+1: #[ram] belongs on a fn: it places the fn's code in SRAM (a static is in SRAM unless it is in flash)
#[ram]
static var buf: [u8; 4] = [0; 4]

trait Bus {
    // error@+1: #[ram] on a fn without a body: put it on the fn that has the code (an impl's method)
    #[ram]
    fn send(&mut self, b: u8)
}

fn main() {
    fast()
}
