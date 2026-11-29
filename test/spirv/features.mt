// mote: check --shaders --host macos-aarch64 --shader-engine spirv
// The SPIR-V the Vulkan engine writes of the constructs the
// conformance tests added (docs/gpu.md §4.3, §10.9; test/gpu/), validated
// by spirv-val as test/spirv/fixtures.txt records (test/spirv/fixture.sh):
// storage buffers of simd<f32, 4> and simd<u32, 2> elements and their
// handle's binds, a swizzle of several lanes written (v.yw = …, v.xz += …,
// a lane at a time), a matrix built of columns and multiplied, the vector
// intrinsics written out (dot, length, normalize, cross, mix), min, max
// and clamp as selects over vectors, a fragment stage whose result is a
// call (`{ sample(t, s, uv) }`), a vertex stage's point size, and the
// handle's draw with LineStrip and depth, and submit().

use gpu

struct Cfg gpu { m: [simd<f32, 2>; 2], s: f32, k: u32 }

shader features {
    uniform cfg: Cfg
    storage vs: [simd<f32, 4>]
    storage us: [simd<u32, 2>]
    texture img: texture<u8x4>
    sampler smp

    compute run(id: u32) workgroup 64 {
        if id >= vs.len() {
            return
        }
        var v = vs[id]
        v.yw = simd(v.x * cfg.s, v.z)
        v.xz += simd(1.0, 2.0)
        let m = mat(simd(v.x, v.y), simd(v.z, v.w))
        let p = m * cfg.m[1] + cfg.m * simd(v.y, v.x)
        let n = normalize(v.xyz) + cross(v.xyz, v.zxy) * length(v)
        let c = clamp(mix(v, v.wzyx, 0.25), -1.0, 1.0)
        vs[id] = simd(p.x, n.y, max(c.z, dot(v, v)), min(c, v.yxwz).w)
        var u = us[id]
        u.yx = u * cfg.k
        us[id] = u
    }

    vertex put(id: u32, v: u32) -> Position {
        let x = vs[v]
        Position { clip: x, @uv: simd(x.x, x.y) }
    }

    fragment paint(uv: simd<f32, 2>) -> simd<f32, 4> { sample(img, smp, uv) }
}

fn main() -> u8 {
    var dev = match gpu.open_compute() {
        Ok(d) => d,
        Err(_) => return 1,
    }
    let c = Cfg { m: [simd<f32, 2>.splat(1.0), simd<f32, 2>.splat(0.5)], s: 2.0, k: 3 }
    var vs = gpu.buffer<simd<f32, 4>>(&dev, 64, gpu.Usage.Storage).unwrap()
    var us = gpu.buffer<simd<u32, 2>>(&dev, 64, gpu.Usage.Storage).unwrap()
    var img = gpu.texture(&dev, 4, 4, gpu.Format.U8x4).unwrap()
    var smp = gpu.sampler(&dev, true).unwrap()
    var tgt = gpu.texture(&dev, 8, 8, gpu.Format.F32x4).unwrap()
    var sh = features.load(&mut dev)
    sh.bind(cfg = &c, vs = &mut vs, us = &mut us, img = &img, smp = &smp)
    sh.dispatch(run, groups = 1)
    sh.submit()
    let _ = dev.target(&tgt)
    sh.draw(put, paint, vertices = 3, topology = LineStrip, depth = true)
    dev.finish()
    dev.target_window()
    vs.release()
    us.release()
    img.release_texture()
    smp.release_sampler()
    tgt.release_texture()
    dev.close()
    0
}
