// mote: size --stacks
// An array of records (docs/stacks.md §2): each push builds its struct in
// place in the slot it reserves (the top moves first, so a call that
// builds the value puts its own arrays above the slot), and elements are
// written through indexing like any array's.
struct Reading { id: u8, value: i16, ok: bool }

fn make(id: u8) -> Reading {
    var digits: [u8; >..] = []
    digits.push(id)
    Reading { id: id, value: (digits[0] as i16) * -3, ok: id % 2 == 0 }
}

fn main() {
    var rs: [Reading; >..] = []
    for i in 0..5 { rs.push(make(i)) }
    rs[1].ok = true
    var good: u8 = 0
    var sum: i16 = 0
    for r in rs {
        if r.ok { good += 1 }
        sum += r.value
    }
    assert(good == 4)
    assert(sum == -30)
    assert(rs[4].id == 4)
}
