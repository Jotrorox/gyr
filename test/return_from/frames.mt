// mote: size --sim --target attiny85
// return e from f in every frame shape (docs/calls.md §5, docs/ir.md §2):
// recursion through the target, generic, unit, never and Result members,
// a payload that is the target's whole Result, a target that is no
// Result, trailing blocks, function values, a target expanded inline,
// methods called directly and through a trait bound, and `return from
// f` without a value. frames.run.sim expects every check to pass.
enum E { Bottom, Range, Unit, Nine, A, B, Big, Odd }
enum Inner { Zero }

static var checks: u8 = 0
static var fails: u8 = 0
static var works: u8 = 0
static var seven: u8 = 7

fn check(ok: bool) {
    checks = checks +% 1
    if !ok { fails = fails +% 1 }
}

fn ok_is(r: Result<u16, E>, v: u16) -> bool {
    match r {
        Ok(x) => x == v,
        Err(_) => false,
    }
}

fn err_is(r: Result<u16, E>, e: E) -> bool {
    match r {
        Ok(_) => false,
        Err(x) => x == e,
    }
}

// Recursion through the target: the innermost active call is the one
// the return reaches.
#[recursive(max_depth = 4)]
fn nest(d: u8) -> Result<u16, E> {
    Ok(level(d))
}

#[recursive(max_depth = 4)]
fn level(d: u8) -> u16 {
    if d == 0 {
        return E.Bottom from nest
    }
    match nest(d - 1) {
        Ok(v) => v + 1,
        Err(_) => 100,
    }
}

// A generic member (one instance per T), a unit member, a member with a
// Result of its own and '?' in it, a member that never returns plainly.
fn get<T>(xs: &[T], i: usize) -> T {
    if i >= xs.len() {
        return E.Range from total
    }
    xs[i]
}

fn need(c: bool) {
    if !c {
        return E.Unit from total
    }
}

fn plain(x: u8) -> Result<u8, Inner> {
    if x == 0 { Err(Inner.Zero) } else { Ok(x) }
}

fn sub(x: u8) -> Result<u8, Inner> {
    let y = plain(x)?
    if y == 9 {
        return E.Nine from total
    }
    Ok(y)
}

fn fail(e: E) -> never {
    return e from total
}

fn total(a: &[u8], b: &[u16], i: usize, x: u8) -> Result<u16, E> {
    need(x != 3)
    if x == 4 {
        fail(E.Big)
    }
    if x == 5 {
        return E.Odd from total
    }
    let s = match sub(x) {
        Ok(v) => v as u16,
        Err(_) => 50,
    }
    Ok(get(a, i) as u16 + get(b, i) + s)
}

// The target's result itself, an Err and the bare error: the payload is
// the whole Result.
fn pick(x: u8) -> u8 {
    if x == 1 {
        return Err(E.A) from mixed
    }
    if x == 2 {
        return E.B from mixed
    }
    if x == 3 {
        return Ok(7) from mixed
    }
    x
}

fn mixed(x: u8) -> Result<u16, E> {
    Ok(pick(x) as u16)
}

// A target that is no Result, with a trailing block and a function
// value on the way.
fn each(xs: &[u8], f: fn(u8)) {
    for x in xs {
        f(x)
    }
}

fn visit(x: u8, v: u8) {
    if x == v {
        return x +% 100 from search
    }
}

fn search(xs: &[u8], v: u8) -> u8 {
    each(xs) { x => visit(x, v) }
    each(xs) { x =>
        if x > 200 {
            return x from search
        }
    }
    0
}

fn twice(f: fn(u8) -> u8, x: u8) -> u8 {
    f(f(x))
}

fn halve(x: u8) -> u8 {
    if x % 2 == 1 {
        return E.Odd from quarter
    }
    x / 2
}

fn quarter(x: u8) -> Result<u16, E> {
    Ok(twice(halve, x) as u16)
}

// A target with a fn parameter is expanded inline: the return lands in
// the expansion.
fn guard(f: fn(u8) -> u8, x: u8) -> Result<u16, E> {
    Ok(f(small(x)) as u16)
}

fn small(x: u8) -> u8 {
    if x > 10 {
        return E.Big from guard
    }
    x
}

fn inc(x: u8) -> u8 { x + 1 }

// Methods: called directly and through a trait bound.
trait Src {
    fn get_one(&self) -> u8
}

struct Strict {
    v: u8,
}

fn get_one(s: &Strict) -> u8 {
    if s.v == 0 {
        return E.A from read_all
    }
    s.v
}

fn through<S: Src>(s: &S) -> u8 {
    s.get_one()
}

fn read_all(a: &Strict, b: &Strict) -> Result<u16, E> {
    Ok(a.get_one() as u16 + through(b) as u16)
}

// A target that returns nothing: `return from f`.
fn stop_if(c: bool) {
    if c {
        return from work
    }
}

fn work(c: bool) {
    stop_if(c)
    works = works + 1
}

fn main() {
    check(ok_is(nest(seven - 5), 101))
    check(err_is(nest(seven - 7), E.Bottom))
    let a: [u8; 3] = [1, 2, 3]
    let b: [u16; 3] = [1000, 2000, 3000]
    check(ok_is(total(&a, &b, 1, seven - 6), 2003))
    check(err_is(total(&a, &b, 3, seven - 6), E.Range))
    check(err_is(total(&a[0..3], &b[0..2], 2, seven - 6), E.Range))
    check(err_is(total(&a, &b, 0, seven - 4), E.Unit))
    check(err_is(total(&a, &b, 0, seven - 3), E.Big))
    check(err_is(total(&a, &b, 0, seven - 2), E.Odd))
    check(err_is(total(&a, &b, 0, seven + 2), E.Nine))
    check(ok_is(total(&a, &b, 0, seven - 7), 1051))
    check(err_is(mixed(seven - 6), E.A))
    check(err_is(mixed(seven - 5), E.B))
    check(ok_is(mixed(seven - 4), 7))
    check(ok_is(mixed(seven + 1), 8))
    let xs: [u8; 4] = [5, 9, 250, 9]
    check(search(&xs, seven + 2) == 109)
    check(search(&xs, seven) == 250)
    check(search(&xs[0..2], seven) == 0)
    check(ok_is(quarter(seven + 1), 2))
    check(err_is(quarter(seven + 3), E.Odd))
    check(err_is(quarter(seven), E.Odd))
    check(ok_is(guard(inc, seven), 8))
    check(err_is(guard(inc, seven + 5), E.Big))
    let s1 = Strict { v: seven }
    let s0 = Strict { v: seven - 7 }
    check(ok_is(read_all(&s1, &s1), 14))
    check(err_is(read_all(&s0, &s1), E.A))
    check(err_is(read_all(&s1, &s0), E.A))
    work(seven == 7)
    work(seven == 8)
    check(works == 1)
}
