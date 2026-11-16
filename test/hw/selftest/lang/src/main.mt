// mote: check
// The language's self-test (docs/hw.md §15): data stacks, a generational
// pool, variable-mode enums and `return e from f`, run on the part. The
// checks are plain functions (no assert: a trap would restart the part,
// and only a blink names the check); main reports.
//
//   1. data stacks (docs/stacks.md): records pushed into a growing array,
//      each built by a call with a growing array of its own; text built
//      from a string;
//   2. a generational pool (docs/bytes.md §5.2): a binary tree of seven
//      keys in Pool(Node, 8, gen), walked in order with a bounded stack of
//      links; its leftmost path;
//   3. variable-mode enums (docs/enums.md): payloads of three sizes packed
//      in a static [Val<u16>..; ..32] and in a growing one, their bytes and
//      their totals, a match on a reference into them;
//   4. `return e from f` (docs/calls.md §5): five records parsed, each
//      field's error returned from load however deep it is found;
//   5. the reboot into BOOTSEL 2 s after the start.
use selftest

// ---- 1. data stacks --------------------------------------------------------------

struct Reading { id: u8, value: i16, ok: bool }

fn make(id: u8) -> Reading {
    var digits: [u8; >..] = []
    digits.push(id)
    digits.push(id + 1)
    Reading { id: id, value: (digits[0] as i16) * -3, ok: digits[1] % 2 == 1 }
}

fn stacks() -> bool {
    var rs: [Reading; >..] = []
    for i in 0..5 { rs.push(make(i)) }
    rs[1].ok = true
    var good: u8 = 0
    var sum: i16 = 0
    for r in rs {
        if r.ok { good += 1 }
        sum += r.value
    }
    var s: [u8; >..] = "abc"
    s.push(100)
    good == 4 && sum == -30 && rs[4].id == 4 && s.len() == 4 && s[0] == 97 && s[3] == 100
}

// ---- 2. a generational pool -----------------------------------------------------

struct Node { key: i16, left: ?&<u8 in pool> Node, right: ?&<u8 in pool> Node }
static pool: Pool(Node, 8, gen) = Pool.new()

fn insert(key: i16) {
    if pool.len == 0 {
        pool.push(Node { key: key })
        return
    }
    var cur = &mut pool[1]
    loop {
        if key == cur.key { return }
        let next = if key < cur.key { cur.left } else { cur.right }
        if let Some(n) = next { cur = n; continue }
        let slot = pool.push(Node { key: key })
        if key < cur.key { cur.left = Some(slot) } else { cur.right = Some(slot) }
        return
    }
}

const KEYS: [i16; 8] = [50, 30, 70, 20, 40, 30, 60, -5]
const SORTED: [i16; 7] = [-5, 20, 30, 40, 50, 60, 70]

static var keys: [i16; ..8] = []

fn walk() {
    var stack: [&Node; ..8] = []
    var cur: ?&Node = Some(&pool[1])
    loop {
        while let Some(n) = cur {
            stack.push(n)
            cur = None
            if let Some(l) = n.left { cur = Some(l) }
        }
        match stack.pop() {
            Some(n) => {
                keys.push(n.key)
                cur = None
                if let Some(r) = n.right { cur = Some(r) }
            }
            None => return,
        }
    }
}

fn pools() -> bool {
    for k in KEYS { insert(k) }
    walk()
    var ok = pool.len == 7 && keys.len() == 7
    var i: usize = 0
    while ok && i < 7 {
        ok = keys[i] == SORTED[i]
        i += 1
    }
    var left: u8 = 0
    var n = &pool[1]
    while let Some(l) = n.left {
        n = l
        left += 1
    }
    ok && left == 3 && n.key == -5
}

// ---- 3. variable-mode enums -----------------------------------------------------

enum Color { Red, Green, Blue }
enum Val<T> { One(T), Two(T, T), Paint(Color) }

static var vals: [Val<u16>..; ..32] = []

fn total(xs: &[Val<u16>..]) -> u16 {
    var t: u16 = 0
    for v in xs {
        match v {
            Val.One(a) => {
                t += a
            }
            Val.Two(a, b) => {
                t += a + b
            }
            Val.Paint(c) => {
                if c == Color.Blue {
                    t += 100
                }
            }
        }
    }
    t
}

fn first_two(xs: &[Val<u16>..]) -> ?&Val<u16>.. {
    for v in xs {
        match v {
            Val.Two(_, _) => return Some(v),
            _ => {}
        }
    }
    None
}

fn fill(to: &mut [Val<u16>..; >..], n: u16) {
    to.push(Val.One(n))
    to.push(Val.Two(n, n))
}

fn enums() -> bool {
    var ok = vals.push(Val.One(5)).is_some() && vals.push(Val.Paint(Color.Blue)).is_some()
    ok = ok && vals.push(Val.Two(1, 2)).is_some()
    ok = ok && vals.byte_len() == 3 + 2 + 5 && total(&vals) == 108
    match first_two(&vals) {
        Some(v) => {
            match v {
                Val.Two(a, b) => {
                    ok = ok && a == 1 && b == 2
                }
                _ => {
                    ok = false
                }
            }
        }
        None => {
            ok = false
        }
    }
    var grown: [Val<u16>..; >..] = []
    fill(&mut grown, 3)
    fill(&mut grown, 4)
    ok && grown.byte_len() == 16 && total(&grown) == 3 + 6 + 4 + 8
}

// ---- 4. return e from f --------------------------------------------------------

enum Error { Short, BadId, BadAge }

struct User {
    id: u8,
    age: u8,
    flags: u8,
}

fn byte(data: &[u8], i: usize) -> u8 {
    if i >= data.len() {
        return Error.Short from load
    }
    data[i]
}

fn parse_id(data: &[u8]) -> u8 {
    let id = byte(data, 0)
    if id == 0 {
        return Error.BadId from load
    }
    id
}

fn parse_age(data: &[u8]) -> u8 {
    let age = byte(data, 1)
    if age > 150 {
        return Error.BadAge from load
    }
    age
}

fn parse_user(data: &[u8]) -> User {
    User { id: parse_id(data), age: parse_age(data), flags: byte(data, 2) }
}

fn load(data: &[u8]) -> Result<User, Error> {
    Ok(parse_user(data))
}

static var records: [u8; 12] = [7, 30, 1, 0, 30, 1, 9, 200, 1, 5, 40, 3]
static var lens: [u8; 5] = [3, 3, 3, 3, 2]

fn user_is(r: Result<User, Error>, id: u8, age: u8, flags: u8) -> bool {
    match r {
        Ok(u) => u.id == id && u.age == age && u.flags == flags,
        Err(_) => false,
    }
}

fn err_is(r: Result<User, Error>, e: Error) -> bool {
    match r {
        Ok(_) => false,
        Err(x) => x == e,
    }
}

fn rec(k: usize) -> Result<User, Error> {
    let at = if k < 4 { k * 3 } else { 9 }
    load(&records[at..at + lens[k] as usize])
}

fn returns() -> bool {
    user_is(rec(0), 7, 30, 1) && err_is(rec(1), Error.BadId) && err_is(rec(2), Error.BadAge) &&
        user_is(rec(3), 5, 40, 3) && err_is(rec(4), Error.Short)
}

async fn main() {
    let c = selftest.start()
    await selftest.check(stacks(), 1)
    await selftest.check(pools(), 2)
    await selftest.check(enums(), 3)
    await selftest.check(returns(), 4)
    await selftest.pass(&c, 2.s())
}
