// mote: check
// Module shapes, which test/shader/modules.mt uses: a gpu struct and a shader
// of a library module (docs/shader.md §13).

pub struct Dot gpu { pub p: simd<f32, 2>, pub w: f32 }

pub shader grow {
    storage dots: [Dot]

    compute run(id: u32) workgroup 4 {
        dots[id].w *= 2.0
    }
}
