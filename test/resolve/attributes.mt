// mote: check
// Attributes carry semantics, so an unknown one is an error, not ignored.

#[isr(TIMER0_COMPA)]
#[ram]
fn tick() {}

// error@+1: unknown attribute 'inline'; known attributes are accel, bench, c_callback, c_leaf, checkfree, claim, comptime, dispatch, executor, format, intrinsic, isr, isr_safe, link, link_name, noinline, pool, ram, recursive, reset, secure, sense, stack_bound, sync, test, thread, trap and wake
#[inline]
fn fast() {}

// error@+2: unknown attribute 'thraed'; known attributes are accel, bench, c_callback, c_leaf, checkfree, claim, comptime, dispatch, executor, format, intrinsic, isr, isr_safe, link, link_name, noinline, pool, ram, recursive, reset, secure, sense, stack_bound, sync, test, thread, trap and wake
#[pool(4)]
#[thraed]
fn worker() {}

trait Bus {
    // error@+1: unknown attribute 'deprecated'; known attributes are accel, bench, c_callback, c_leaf, checkfree, claim, comptime, dispatch, executor, format, intrinsic, isr, isr_safe, link, link_name, noinline, pool, ram, recursive, reset, secure, sense, stack_bound, sync, test, thread, trap and wake
    #[deprecated]
    fn send(&mut self, b: u8)
}

// error@+1: unknown attribute 'section'; known attributes are accel, bench, c_callback, c_leaf, checkfree, claim, comptime, dispatch, executor, format, intrinsic, isr, isr_safe, link, link_name, noinline, pool, ram, recursive, reset, secure, sense, stack_bound, sync, test, thread, trap and wake
#[section(".noinit")]
static buf: [u8; 16] = undefined
