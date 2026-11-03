// mote: check
// A var reference may be pointed elsewhere; stores go through it.
struct Node { key: i16 }
fn f() -> i16 {
    var a = Node { key: 1 }
    var b = Node { key: 2 }
    var cur = &mut a
    cur.key = 5
    cur = &mut b
    cur.key = 6
    a.key + b.key
}
