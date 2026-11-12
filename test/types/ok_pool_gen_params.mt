// mote: check
// A generational link is a value anywhere (docs/bytes.md §5.1, §5.2): a
// parameter, a result, a static, an array element; it reads as the
// reference to its slot where one is wanted.
struct Item { v: u8 }
static items: Pool(Item, 8, gen) = Pool.new()
static var RECENT: [?&<u8 in items> Item; 2] = [None, None]

fn make(v: u8) -> &<u8 in items> Item { items.push(Item { v: v }) }

fn read(r: &Item) -> u8 { r.v }

fn main() -> u8 {
    let a = make(1)
    RECENT[0] = Some(a)
    RECENT[1] = Some(make(2))
    var sum: u8 = read(a)
    for o in RECENT {
        if let Some(l) = o { sum = sum + l.v }
    }
    sum
}
