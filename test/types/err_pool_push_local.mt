// mote: check
// push gives a link that names its pool, so only a static pool has one.
struct Item { v: u8 }

fn fill() {
    var p: Pool(Item, 4) = Pool.new()
    // error@+1: push gives a link that names its pool, so the pool must be a static
    p.push(Item { v: 1 })
}
