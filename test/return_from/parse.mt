// mote: size --sim --target attiny85
// The parser of doc.pdf ("Errors"): load reads a user record and
// parse_user its fields; a field that is wrong returns its error from
// load however many frames up that is (`if !ok { return Error.BadAge
// from load }`), and every function in between keeps its plain signature
// (docs/calls.md §5, docs/ir.md §2). parse_try.mt is the same program
// with Result and '?'; size.sh asserts the two images are the same size
// within a few bytes. parse.run.sim runs it: five records, five checks.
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
static var checks: u8 = 0
static var fails: u8 = 0

fn check(ok: bool) {
    checks = checks +% 1
    if !ok { fails = fails +% 1 }
}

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

fn main() {
    check(user_is(rec(0), 7, 30, 1))
    check(err_is(rec(1), Error.BadId))
    check(err_is(rec(2), Error.BadAge))
    check(user_is(rec(3), 5, 40, 3))
    check(err_is(rec(4), Error.Short))
}
