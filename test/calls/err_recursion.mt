// mote: check
// doc.pdf: "Recursion is forbidden unless annotated #[recursive(max_depth
// = N)]". mote check refuses it on the cycles it sees (docs/calls.md §3),
// with mote stack's wording (docs/stack.md §2): each function of a cycle
// that a runtime entry point reaches needs the bound. Not refused: a
// function only comptime runs, one nothing reaches, and an async fn
// calling itself (a future, not a frame; awaiting itself is async
// lowering's error).
static var out: u16 = 0

// error@+1: recursion without a bound: fib calls fib; #[recursive(max_depth = N)] tells mote stack how deep it goes
fn fib(k: u8) -> u16 {
    if k < 2 { k as u16 } else { fib(k - 1) +% fib(k - 2) }
}

#[recursive(max_depth = 4)]
fn ping(k: u8) -> u8 {
    if k == 0 { 0 } else { pong(k - 1) +% 1 }
}

// error@+1: recursion without a bound: pong calls ping, which calls pong; #[recursive(max_depth = N)] tells mote stack how deep it goes
fn pong(k: u8) -> u8 {
    if k == 0 { 1 } else { ping(k - 1) +% 2 }
}

struct Node { depth: u8 }

// error@+1: recursion without a bound: walk calls walk; #[recursive(max_depth = N)] tells mote stack how deep it goes
fn walk(n: &Node) -> u8 {
    let next = Node { depth: n.depth -% 1 }
    if n.depth == 0 { 0 } else { next.walk() +% 1 }
}

fn count(n: u32) -> u32 { if n == 0 { 0 } else { count(n - 1) + 1 } }
const C: u32 = comptime count(5)

fn never_called(n: u8) -> u8 { never_called(n) }

async fn spawner(n: u8) {
    if n > 0 { let h = spawner(n - 1) }
}

// error@+1: recursion without a bound: isr_loop calls isr_loop; #[recursive(max_depth = N)] tells mote stack how deep it goes
#[isr_safe] fn isr_loop() { isr_loop() }

#[isr(INT0)]
fn edge() { isr_loop() }

fn main() -> never {
    let n = Node { depth: 3 }
    loop {
        out = fib(5) +% ping(3) as u16 +% walk(&n) as u16 +% C as u16
        let f = spawner(2)
    }
}
