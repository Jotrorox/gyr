// mote: check
// #[recursive] states its bound; #[isr_safe] marks a function an ISR may
// call and takes nothing.

#[recursive(max_depth = 8)]
fn depth(n: u8) -> u8 { if n == 0 { 0 } else { depth(n - 1) +% 1 } }

#[isr_safe]
fn clear_flag() {}

// error@+1: #[recursive] needs a bound: #[recursive(max_depth = N)]
#[recursive]
fn unbounded(n: u8) -> u8 { if n == 0 { 0 } else { unbounded(n - 1) } }

// error@+1: #[recursive] needs a bound: #[recursive(max_depth = N)]
#[recursive(depth = 4)]
fn misnamed(n: u8) -> u8 { n }

// error@+1: #[isr_safe] takes no arguments
#[isr_safe(always)]
fn noisy() {}
