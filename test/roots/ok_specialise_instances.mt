// mote: check --roots
// One instance per distinct root pattern: static, caller-owned, a local,
// two locals in different scopes, an interior root.
fn first(a: &[u8], b: &[u8]) -> &[u8] { a }

static S: [u8; 2] = [1, 2]

fn via(p: &[u8]) -> usize { first(p, &S).len() }

fn main() -> usize {
    let x: [u8; 2] = [3, 4]
    var g: [u8; ..4] = []
    g.push(1)
    var n = first(&S, &S).len() + first(&x, &S).len()
    {
        let y: [u8; 1] = [5]
        n = n + first(&x, &y).len() + first(&y, &x).len() + via(&x)
        n = n + first(&g[0..1], &x).len()
    }
    n
}
