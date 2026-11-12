// mote: size --sim --target attiny85
// parse.mt written with Result and '?' (docs/calls.md §5): every function
// between load and the field that fails returns a Result, and each call
// of one is followed by '?'. The bytes are what parse.mt's are within a
// few (size.sh); parse_try.run.sim runs the same five checks.
enum Error { Short, BadId, BadAge }

struct User {
    id: u8,
    age: u8,
    flags: u8,
}

fn byte(data: &[u8], i: usize) -> Result<u8, Error> {
    if i >= data.len() {
        return Err(Error.Short)
    }
    Ok(data[i])
}

fn parse_id(data: &[u8]) -> Result<u8, Error> {
    let id = byte(data, 0)?
    if id == 0 {
        return Err(Error.BadId)
    }
    Ok(id)
}

fn parse_age(data: &[u8]) -> Result<u8, Error> {
    let age = byte(data, 1)?
    if age > 150 {
        return Err(Error.BadAge)
    }
    Ok(age)
}

fn parse_user(data: &[u8]) -> Result<User, Error> {
    Ok(User { id: parse_id(data)?, age: parse_age(data)?, flags: byte(data, 2)? })
}

fn load(data: &[u8]) -> Result<User, Error> {
    Ok(parse_user(data)?)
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
