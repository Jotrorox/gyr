// mote: ir -v --after reach
// Entry points (docs/passes.md §2): main, every #[isr] and every
// #[thread]. Without a device a vector has no number (`vector -`). After
// reach an instance is pending: pass mono instantiates it.
#[isr_safe]
fn id<T>(x: T) -> T { x }
#[isr_safe]
fn helper() -> u8 { id(7 as u8) }

#[isr(INT0)]
fn edge() { let a = helper() }

#[thread]
fn worker() { let b = helper() }

fn main() -> never { loop {} }

fn unused() {}
