// mote: check
// The ? form of a generational link is an ordinary Option (docs/bytes.md
// §5.2): is_some, is_none, match, unwrap and unwrap_or all read a
// stale link as None.
struct Item { v: u8 }
static items: Pool(Item, 4, gen) = Pool.new()
static var HELD: ?&<u8 in items> Item = None

fn value(o: ?&<u8 in items> Item) -> u8 {
    match o {
        Some(l) => items[l].v,
        None => 0,
    }
}

fn main() -> u8 {
    HELD = Some(items.push(Item { v: 7 }))
    let live = HELD.is_some() && !HELD.is_none()
    let l = HELD.unwrap()
    items.free(l)
    let gone = HELD.unwrap_or(l)
    if live { value(HELD) + items[gone].v } else { 0 }
}
