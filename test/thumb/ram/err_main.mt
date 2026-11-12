// mote: build --sim
// #[ram] on fn main (docs/thumb.md §15): the startup falls into main, so
// it stays in flash; the functions whose timing matters go to SRAM.
static var out: u32 = 0

#[ram]
// error@+1: #[ram] on fn main: the startup falls into main, which runs from flash; mark the functions whose timing matters #[ram] instead
fn main() {
    out = 1
}
