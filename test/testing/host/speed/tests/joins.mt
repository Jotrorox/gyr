// mote: check
// Round 3 of task 87's speed work (docs/host.md §17, docs/passes.md §9),
// run natively by ../../run.sh: a recursive function's base case at its
// own calls (step 1c), a small join copied into its predecessors and what
// the edge into a block says of an integer (pass_taildup, pass_eqknown),
// a length known on every path (pass_lenreg), a check a dominating one
// made (pass_checkdom) and an Option<&T> parameter passed as its word
// (pass_niche_params). Each test compares with the same computation done
// so that the passes cannot apply (a count from a static, a loop); the
// tests that end in `_traps` must trap where the code as written trapped.
static var S_DEPTH: i64 = 9
static var S_MIN: i64 = -0x7fff_ffff_ffff_ffff - 1
static var S_N: u32 = 300

const JNONE: u32 = 0xffffffff

struct TNode { l: u32, r: u32 }

#[recursive(max_depth = 32)]
fn make(pool: &mut [TNode; >..], depth: i64) -> u32 {
    if depth == 0 {
        pool.push(TNode { l: JNONE, r: JNONE })
        return (pool.len() - 1) as u32
    }
    let l = make(pool, depth - 1)
    let r = make(pool, depth - 1)
    pool.push(TNode { l: l, r: r })
    (pool.len() - 1) as u32
}

#[recursive(max_depth = 32)]
fn check(pool: &[TNode; >..], n: u32) -> i64 {
    let l = pool[n].l
    if l == JNONE { return 1 }
    let r = pool[n].r
    if r == JNONE { return 1 }
    1 + check(pool, l) + check(pool, r)
}

// the same tree by a loop over a stack of depths: no recursion
fn make_ref(pool: &mut [TNode; >..], depth: i64) -> u32 {
    var stack: [u32; >..<] = []
    var level: [i64; >..<] = []
    // post-order: a node is pushed after its two children
    var todo: [i64; >..<] = []
    todo.push(depth)
    while todo.len() > 0 {
        let d = todo[todo.len() - 1]
        todo.pop()
        if d >= 0 {
            if d == 0 {
                pool.push(TNode { l: JNONE, r: JNONE })
                stack.push((pool.len() - 1) as u32)
                level.push(0)
            } else {
                todo.push(-d)
                todo.push(d - 1)
                todo.push(d - 1)
            }
        } else {
            let r = stack[stack.len() - 1]
            stack.pop()
            let l = stack[stack.len() - 1]
            stack.pop()
            level.pop()
            level.pop()
            pool.push(TNode { l: l, r: r })
            stack.push((pool.len() - 1) as u32)
            level.push(-d)
        }
    }
    stack[0]
}

#[test]
fn base_case_at_calls() {
    var pool: [TNode; >..] = []
    let root = make(&mut pool, S_DEPTH)
    var pref: [TNode; >..] = []
    let rref = make_ref(&mut pref, S_DEPTH)
    assert(pool.len() == pref.len())
    assert(root == rref)
    for i in 0..pool.len() {
        assert(pool[i].l == pref[i].l)
        assert(pool[i].r == pref[i].r)
    }
    assert(check(&pool, root) == (1 << (S_DEPTH + 1)) - 1)
    var small: [TNode; >..] = []
    assert(check(&small, make(&mut small, 0)) == 1)
    assert(check(&small, make(&mut small, 1)) == 3)
}

// the base case's check at the call traps as the callee's did
#[test]
fn base_case_traps() {
    var pool: [TNode; >..] = []
    pool.push(TNode { l: 5, r: 6 })
    pool.push(TNode { l: 0, r: 0 })
    let n = check(&pool, 0)
    assert(n == 0)
}

#[test]
fn depth_minus_one_traps() {
    var pool: [TNode; >..] = []
    let n = make(&mut pool, S_MIN)
    assert(n == 0)
}

enum Ev {
    Tick,
    Move { id: i32, dx: i16 },
    Say { id: i32, text: [u8; ..7] },
    Quit { id: i32, code: u8 },
}

#[test]
fn walk_steps_by_variant() {
    var log: [Ev..; >..] = []
    var n: u32 = 0
    var expect: i64 = 0
    for i in 0..S_N {
        let k = i % 4
        if k == 0 {
            log.push(Ev.Tick)
            expect += 1
        } else if k == 1 {
            log.push(Ev.Move { id: i as i32, dx: -3 })
            expect += i as i64 - 3
        } else if k == 2 {
            var t: [u8; ..7] = []
            t.push(b'a').unwrap()
            t.push(b'b').unwrap()
            log.push(Ev.Say { id: i as i32, text: t })
            expect += i as i64 + 2 + 97
        } else {
            log.push(Ev.Quit { id: i as i32, code: 7 })
            expect += i as i64 + 7
        }
        n += 1
    }
    var total: i64 = 0
    var count: u32 = 0
    for e in log {
        total += match e {
            Ev.Tick => 1,
            Ev.Move { id, dx } => id as i64 + dx as i64,
            Ev.Say { id, text } => id as i64 + text.len() as i64 + text[0] as i64,
            Ev.Quit { id, code } => id as i64 + code as i64,
        }
        count += 1
    }
    assert(count == n)
    assert(total == expect)
}

// pushes on either side of a join: the length in a register across blocks
fn pushes(out: &mut [u32; >..], k: u32) {
    if k % 3 == 0 {
        out.push(k)
    } else if k % 3 == 1 {
        out.push(k + 100)
        out.push(k + 200)
    }
    out.push(out.len() as u32)
}

#[test]
fn length_across_joins() {
    var out: [u32; >..] = []
    for k in 0..S_N { pushes(&mut out, k) }
    var i: usize = 0
    var k: u32 = 0
    while k < S_N {
        if k % 3 == 0 {
            assert(out[i] == k)
            i += 1
        } else if k % 3 == 1 {
            assert(out[i] == k + 100)
            assert(out[i + 1] == k + 200)
            i += 2
        }
        assert(out[i] == i as u32)
        i += 1
        k += 1
    }
    assert(i == out.len())
}

struct JCell { v: i32, next: ?&JCell }

#[recursive(max_depth = 400)]
fn sum_chain(c: ?&JCell) -> i64 {
    match c {
        Some(n) => n.v as i64 + sum_chain(n.next),
        None => 0,
    }
}

#[test]
fn option_parameter_as_word() {
    let a = JCell { v: 5, next: None }
    let b = JCell { v: -7, next: Some(&a) }
    let c = JCell { v: 11, next: Some(&b) }
    assert(sum_chain(Some(&c)) == 9)
    assert(sum_chain(Some(&a)) == 5)
    assert(sum_chain(None) == 0)
}

// a signed dividend not below 0: its remainder fits a digit
fn jdigits(v: i64) -> u32 {
    var d = v
    var s: u32 = 0
    while d > 0 {
        s += (b'0' + (d % 10) as u8) as u32
        d /= 10
    }
    s
}

#[test]
fn remainder_of_positive() {
    assert(jdigits(1234) == 4 * 48 + 10)
    assert(jdigits(0) == 0)
    assert(jdigits(-5) == 0)
}

// the parameter's word may be 0 (None): a walk that tests it first (the
// loop's head) must not take it as a reference (it once skipped the first
// test and read through a null word: link_branches in round3.mt)
fn walk_word(c: ?&JCell) -> i32 {
    var t: i32 = 0
    var at = c
    loop {
        match at {
            Some(n) => {
                t += n.v
                at = n.next
            }
            None => break,
        }
    }
    t
}

fn first_or(c: ?&JCell, d: i32) -> i32 {
    match c {
        Some(n) => n.v,
        None => d,
    }
}

#[test]
fn option_word_may_be_none() {
    let a = JCell { v: 7, next: None }
    let b = JCell { v: S_N as i32, next: Some(&a) }
    assert(walk_word(Some(&b)) == 307)
    assert(walk_word(None) == 0)
    assert(first_or(None, -4) == -4)
    assert(first_or(Some(&a), -4) == 7)
}
