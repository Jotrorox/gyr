// mote: check
// v.to_bytes() on a wire value of fixed size is its bytes, a [u8; size]
// (docs/bytes.md §2): wire structs, enums, arrays and Options of them,
// relative links included; and a struct of Mote's own layout that has no
// padding, which is wire layout by construction (doc.pdf's tree Node).
struct Node wire { key: i16, next: ?&<u8> Node }
struct Pool wire { nodes: [Node; 4], n: u8 }
struct Sample wire { seq: u16, temp: q<8, 8>, node: [u8; ..8] }
struct Pair { key: i16, a: u8, b: u8 }

fn images(p: &Pool, s: Sample, q: Pair) -> usize {
    let a: [u8; 13] = p.to_bytes()
    let b: [u8; 13] = s.to_bytes()
    let c = p.nodes.to_bytes()
    let d: [u8; 4] = q.to_bytes()
    a.len() + b.len() + c.len() + d.len()
}
