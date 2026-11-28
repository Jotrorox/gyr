// mote: check
// A handle keeps what bind gives it (docs/shader.md §4, docs/roots.md): one
// with a local's buffer bound cannot be returned past the local's end.

struct Item gpu { v: f32, n: u32 }

shader s {
    storage items: [Item]

    compute run(id: u32) workgroup 64 {
        items[id].v = 1.0
    }
}

fn make() -> Shader<s, Loaded> {
    var items: [Item; 4] = [Item { v: 0.0, n: 0 }; 4]
    var sh = s.load()
    sh.bind(items = &mut items)
    sh // error@+0: cannot return a reference to local 'items' from 'make': it ends when 'make' returns
}

fn main() {
    var sh = make()
    sh.dispatch(run, groups = 1)
}
