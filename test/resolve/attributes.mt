// mote: check
// Attributes carry semantics, so an unknown one is an error, not ignored.

#[isr(TIMER0_COMPA)]
#[ram]
fn tick() {}

// error@+1: unknown attribute 'inline'; known attributes are bench, checkfree, claim, dispatch, executor, isr, isr_safe, pool, ram, recursive, secure, test, thread and trap
#[inline]
fn fast() {}

// error@+2: unknown attribute 'thraed'; known attributes are bench, checkfree, claim, dispatch, executor, isr, isr_safe, pool, ram, recursive, secure, test, thread and trap
#[pool(4)]
#[thraed]
fn worker() {}

trait Bus {
    // error@+1: unknown attribute 'deprecated'; known attributes are bench, checkfree, claim, dispatch, executor, isr, isr_safe, pool, ram, recursive, secure, test, thread and trap
    #[deprecated]
    fn send(&mut self, b: u8)
}

// error@+1: unknown attribute 'section'; known attributes are bench, checkfree, claim, dispatch, executor, isr, isr_safe, pool, ram, recursive, secure, test, thread and trap
#[section(".noinit")]
static buf: [u8; 16] = undefined
