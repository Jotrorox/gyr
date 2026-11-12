// mote: check
// A target that returns nothing: `return from f`, with no value.
static var count: u8 = 0
fn stop_if(c: bool) {
    if c { return from work }
}
fn work(c: bool) {
    stop_if(c)
    count = count +% 1
}
fn main() {
    work(true)
}
