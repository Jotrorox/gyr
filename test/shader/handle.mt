// mote: check
// The handle on every engine (docs/shader.md §4): load, bind by name with
// the bindings' types, dispatch a compute stage, readback, submit; a
// handle kept in a struct, written as Shader<S, Loaded>; bound on every
// path, in a loop too.

struct Item gpu { v: f32, n: u32 }
struct Frame gpu { k: f32, count: u32 }

shader s {
    uniform frame: Frame
    storage items: [Item]
    storage seen: &[u32]

    compute run(id: u32) workgroup 64 {
        if id < items.len() {
            items[id].v = frame.k * items[id].v + seen[id] as f32
        }
    }
}

struct Holder {
    sh: Shader<s, Loaded>,
}

fn step(h: &mut Holder, n: u32) {
    h.sh.dispatch(run, groups = n / 64 + 1)   // taken as bound: a handle the fn is given
}

fn main() {
    let f = Frame { k: 0.5, count: 128 }
    var items: [Item; 128] = [Item { v: 1.0, n: 0 }; 128]
    let seen: [u32; 128] = [0; 128]
    var sh = s.load()
    if f.count > 64 {
        sh.bind(frame = &f, seen = &seen)
    } else {
        sh.bind(seen = &seen, frame = &f)
    }
    for _ in 0..4 {
        sh.bind(items = &mut items)
        sh.dispatch(run, groups = 2)
    }
    sh.bind(items = &mut items)
    sh.dispatch(run, 2)
    sh.submit()
    sh.readback(&items).block()
    var h = Holder { sh: s.load() }
    step(&mut h, 128)
}
