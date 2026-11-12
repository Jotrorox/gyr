// mote: check
// free takes a link of the pool it is called on, also through a parameter
// or a local Option (docs/bytes.md §5.2); free gives nothing.
struct Item { v: u8 }
static items: Pool(Item, 16, gen) = Pool.new()

fn release(l: &<u8 in items> Item) {
    let r: () = items.free(l)
    r
}

fn main() {
    let a = items.push(Item { v: 1 })
    let b: ?&<u8 in items> Item = Some(items.push(Item { v: 2 }))
    release(a)
    if let Some(l) = b { items.free(l) }
}
