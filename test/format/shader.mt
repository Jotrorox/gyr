// mote: fmt -o -
// A shader block is laid out verbatim, bindings, stage headers and bodies
// as written, comments and all (docs/shader.md §2); only what is around it
// moves.
struct  Item  gpu { v: f32 }
shader   tidy {
    uniform   item:  Item      // spaced as written
    storage out: [Item]

    compute run(id:   u32) workgroup 8 {
          out[id] = item      // indented as written
    }
}
const  AFTER: u8 = 1
