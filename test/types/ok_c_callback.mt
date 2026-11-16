// mote: check
// A #[c_callback] fn (docs/cabi.md §6): a C signature, a body, no await;
// passed to C by its name, and C may call it by its name too.
struct Ev c { kind: u8, at: u32 }
extern "C" fn on_event(cb: fn(&Ev, *mut u8) -> i32, ctx: *mut u8)
extern "C" fn context() -> *mut u8
#[c_callback]
fn handle(e: &Ev, ctx: *mut u8) -> i32 {
    if ctx.is_null() { 0 } else { e.kind as i32 }
}
#[c_callback]
fn mote_tick(n: u32) {}
fn start() {
    on_event(handle, context())
}
