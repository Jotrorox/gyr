// mote: check
// What crosses extern "C" (docs/cabi.md §2): integers, bool, f32, c-layout
// structs by value and behind references, raw pointers (only here and in
// c-layout structs), a slice as a { data, len } pair, ?&T as a pointer
// that may be null, a #[c_callback] fn passed by its name.
struct Point c { x: i16, y: i16 }
struct Node c { value: u32, next: *mut Node, tag: [u8; 4] }

extern "C" {
    fn cmp(a: &Point, b: &Point) -> i32
    fn mid(a: Point, b: Point) -> Point
    fn scale(v: f32, ok: bool) -> f32
    fn sum(data: &[u8]) -> u32
    fn fill(out: &mut [u16], with: u16)
    fn head() -> *mut Node
    fn find(list: ?&Node, key: u32) -> ?&Node
    fn walk(list: *Node, each: fn(*mut Node, u32) -> i32)
    #[stack_bound(256)]
    fn wide(a: u64, b: i64, c: usize, d: i8) -> u64
}

extern "C" fn free_node(n: *mut Node)

#[c_callback]
fn visit(n: *mut Node, depth: u32) -> i32 {
    if n.is_null() { -1 } else { depth as i32 }
}

fn use_all() -> u32 {
    let p = Point { x: 1, y: 2 }
    let d: [u8; 2] = [1, 2]
    var buf: [u16; 4] = [0, 0, 0, 0]
    fill(&mut buf, 7)
    walk(head(), visit)
    free_node(head())
    let m = mid(p, p)
    let n = find(None, 3)
    sum(&d) + cmp(&p, &m) as u32 + wide(1, 2, 3, 4) as u32 + scale(1.5, true) as u32
}
