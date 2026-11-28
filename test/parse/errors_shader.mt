// mote: parse
// A shader's lines are bindings and stages; a stage body's brackets must
// nest (and count against MAX_DEPTH like any other nesting); after a bad
// line the parser goes on at the next (docs/shader.md §2).
shader broken {
    uniform frame: Frame
    varying x: f32 // error@+0: expected a binding (uniform, storage, texture, sampler, push) or a stage (compute, vertex, fragment) in shader 'broken', found identifier 'varying'
    storage ps [Particle] // error@+0: expected ':' and the binding's type, found '['
    compute step(id: u32) { // error@+0: expected 'workgroup N' after a compute stage's inputs, found '{'
        return
    }
    vertex corner(v: u32) -> Position {
        let p = (ps[v] } // error@+0: '}' does not close the '(' at 13:17
}
