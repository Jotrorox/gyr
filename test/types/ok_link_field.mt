// mote: check
// A relative link reads and writes as the reference it stores
// (docs/bytes.md §5): n.next is a ?&Node, and assigning a reference to it
// stores the offset from the field to the target.
struct Node wire { val: u8, next: ?&<u16> Node }
struct List wire { nodes: [Node; 3] }

fn link(l: &mut List) {
    l.nodes[0].next = Some(&l.nodes[2])
    l.nodes[2].next = None
}

fn walk(l: &List) -> u16 {
    var sum: u16 = 0
    var cur: ?&Node = Some(&l.nodes[0])
    while let Some(n) = cur {
        sum = sum + n.val as u16
        cur = n.next
    }
    sum
}
