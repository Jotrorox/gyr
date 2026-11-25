// mote: ir --verify --host macos-aarch64 --check-roots
// --check-roots on a host (docs/host.md §13.3, docs/ir.md §4): before the
// store of each assignment through a reference, intrinsic root_check with
// the place's address and bytes and the current extent of each root root
// inference found for the place: local 'local' and static 'S' their whole
// objects, the growing array 'xs' its header and its elements below the
// length, the target of parameter 'p' (set is inlined into main) none, so
// only what is live is checked there. Stores straight to a local or a
// static by name are not through a reference and have none.
struct P { x: u32, y: u32 }

static var S: P = P { x: 0, y: 0 }

fn set(p: &mut P, v: u32) {
    p.x = v
}

fn main() -> u8 {
    var local = P { x: 1, y: 2 }
    let r = &mut local
    r.y = 5
    set(&mut S, 3)
    let s = &mut S
    s.x += 1
    var xs: [u32; >..] = [1, 2, 3]
    let e = &mut xs[1]
    e = 9
    local.x = 4
    (local.y + S.x + xs[1]) as u8
}
