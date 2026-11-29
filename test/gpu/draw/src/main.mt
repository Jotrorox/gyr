// mote: check --host macos-aarch64
// The graphics half of Lane Mote and every handle operation, off the
// screen (docs/gpu.md §10.8, §10.9): a device with no window
// (open_compute), textures as render targets (gpu.target), read back
// (gpu.read_texture) and checked, each check a line test/gpu/run.sh holds
// to test/gpu/expected/draw.txt on every GPU engine (msl, and spirv
// through MoltenVK): `exact` lines bit for bit, `ulp N` within N ulps. On
// f32x4 targets a colour is stored as the fragment stage made it, so
// what is checked is the lane's arithmetic and the rasteriser's coverage,
// not a conversion.
//
//   fill      two triangles over the target, a flat colour: every pixel
//   where     the pixel input: each pixel's centre, and the depth
//   up        clip space has +y up: a strip over the top half colours the
//             top rows of the texture (rows from the top)
//   smooth    an f32 varying across the target, at each pixel centre
//   points    a point list: a pixel each, at its centre (a point is a pixel)
//   lines     a line list and a line strip, the pixels each lights
//   blend     alpha blending over a cleared target
//   depth     two quads, the nearer kept in either order with depth, the
//             later without
//   sample    a texture sampled in the fragment stage (nearest), unorm8
//             texels read as f32
//   storage   a compute stage writing f32x4 and u32 textures, read back;
//             one reading a u8x4 texture into a buffer
//   two       two targets in one frame, a submit() between draws, several
//             shaders loaded at once
use gpu
use gpu.{Buffer, Texture, Usage}
use hal.host
use fmt.sink
use fmt.float
use os.stdio
use os.env

struct V gpu { pos: simd<f32, 4>, col: simd<f32, 4> }
struct P gpu { base: u32, inst: u32, size: simd<f32, 2> }

shader paint {
    push pk: P
    storage vs: &[V]

    vertex put(id: u32, v: u32) -> Position {
        let x = vs[pk.base + id * pk.inst + v]
        Position { clip: x.pos, @col: x.col, @k: id, @u: x.pos.x }
    }

    fragment solid(col: simd<f32, 4>, k: u32) -> simd<f32, 4> {
        if k > 100 {
            return simd(0.0, 0.0, 0.0, 0.0)
        }
        col
    }

    fragment where_(pixel: simd<f32, 4>) -> simd<f32, 4> { simd(pixel.x, pixel.y, pixel.z, 1.0) }

    fragment smooth(u: f32, k: u32) -> simd<f32, 4> { simd(u, k as f32, 0.0, 1.0) }
}

shader look {
    push pk: P
    storage vs: &[V]
    texture img: texture<u8x4>
    sampler near

    vertex put(id: u32, v: u32) -> Position {
        let x = vs[pk.base + id * pk.inst + v]
        Position { clip: x.pos }
    }

    fragment tex(pixel: simd<f32, 4>) -> simd<f32, 4> {
        sample(img, near, simd(pixel.x / pk.size.x, pixel.y / pk.size.y))
    }
}

shader store {
    texture fo: texture<f32x4>
    texture uo: texture<u32>

    compute run(id: u32) workgroup 16 {
        let x = id % 4
        let y = id / 4
        fo.write(simd(x, y), simd(x as f32 * 0.5, y as f32 + 0.25, -1.0, 2.0))
        uo.write(simd(x, y), id * 1000 + 7)
    }
}

shader peek {
    texture src: texture<u8x4>
    storage got: [simd<f32, 4>]

    compute run(id: u32) workgroup 16 {
        got[id] = src.read(simd(id % 4, id / 4))
    }
}

const W: u32 = 16

// A vertex at clip (x, y, z) with a colour.
fn vx(x: f32, y: f32, z: f32, c: simd<f32, 4>) -> V { V { pos: simd<f32, 4>.from([x, y, z, 1.0]), col: c } }

fn rgba(r: f32, g: f32, b: f32, a: f32) -> simd<f32, 4> { simd<f32, 4>.from([r, g, b, a]) }

// The clip x of pixel column p's centre, the clip y of row p's (rows from
// the top: clip space has +y up).
fn cx(p: u32) -> f32 { (2 * p + 1) as f32 / W as f32 - 1.0 }

fn cy(p: u32) -> f32 {
    let one: f32 = 1.0
    one - (2 * p + 1) as f32 / W as f32
}

// Channel c of pixel (x, y) of an f32x4 texture of width w read back, as bits.
fn px(t: &[u8], w: u32, x: u32, y: u32, c: u32) -> u32 {
    let o = (((y * w + x) * 4 + c) * 4) as usize
    t[o] as u32 | (t[o + 1] as u32) << 8 | (t[o + 2] as u32) << 16 | (t[o + 3] as u32) << 24
}

fn line(o: &mut stdio.Stdout, kind: &[u8], name: &[u8]) {
    let _ = stdio.write(o, kind)
    let _ = stdio.write(o, " draw.")
    let _ = stdio.write(o, name)
}

fn end(o: &mut stdio.Stdout) {
    let _ = stdio.write(o, "\n")
}

// Pixels whose colour is not black, row by row: each row's count.
fn rows(o: &mut stdio.Stdout, t: &[u8], name: &[u8]) {
    line(o, "exact", name)
    for y in 0..W {
        var n: u32 = 0
        for x in 0..W {
            if px(t, W, x, y, 0) != 0 || px(t, W, x, y, 1) != 0 || px(t, W, x, y, 2) != 0 {
                n += 1
            }
        }
        let _ = sink.print(o, " {}", n)
    }
    end(o)
}

async fn main() -> u8 {
    var o = stdio.stdout()
    var e = stdio.stderr()
    var dev = match gpu.open_compute() {
        Ok(d) => d,
        Err(_) => {
            let _ = sink.print(&mut e, "draw: no device\n")
            host.end(2)
        }
    }
    let red = rgba(1.0, 0.0, 0.0, 1.0)
    let green = rgba(0.0, 1.0, 0.0, 1.0)
    let col = rgba(0.25, 0.5, 0.75, 1.0)
    let one: f32 = 1.0
    // the vertices of every draw, one buffer; each draw's base
    var vb: Buffer<V> = gpu.buffer<V>(&dev, 64, Usage.Storage).unwrap()
    let quads: [V; 40] = [
        // 0: the whole target, two triangles
        vx(-1.0, -1.0, 0.0, col), vx(1.0, -1.0, 0.0, col), vx(-1.0, 1.0, 0.0, col),
        vx(1.0, -1.0, 0.0, col), vx(1.0, 1.0, 0.0, col), vx(-1.0, 1.0, 0.0, col),
        // 6: the top half as a strip, at depth 0.25
        vx(-1.0, 0.0, 0.25, green), vx(1.0, 0.0, 0.25, green), vx(-1.0, 1.0, 0.25, green), vx(1.0, 1.0, 0.25, green),
        // 10: the whole target as a strip at depth 0.5, red
        vx(-1.0, -1.0, 0.5, red), vx(1.0, -1.0, 0.5, red), vx(-1.0, 1.0, 0.5, red), vx(1.0, 1.0, 0.5, red),
        // 14: the whole target at depth 0.25, green
        vx(-1.0, -1.0, 0.25, green), vx(1.0, -1.0, 0.25, green), vx(-1.0, 1.0, 0.25, green), vx(1.0, 1.0, 0.25, green),
        // 18: four points at pixel centres (1, 1), (14, 1), (3, 12), (8, 8)
        vx(cx(1), cy(1), 0.0, col), vx(cx(14), cy(1), 0.0, col),
        vx(cx(3), cy(12), 0.0, col), vx(cx(8), cy(8), 0.0, col),
        // 22: a line across row 5 (through the pixel centres), then a strip down column 2 and along row 13
        vx(-one, cy(5), 0.0, col), vx(one, cy(5), 0.0, col),
        vx(cx(2), one, 0.0, col), vx(cx(2), cy(13), 0.0, col), vx(one, cy(13), 0.0, col),
        // 27: a quarter-transparent red over the whole target
        vx(-1.0, -1.0, 0.0, rgba(1.0, 0.0, 0.0, 0.25)), vx(1.0, -1.0, 0.0, rgba(1.0, 0.0, 0.0, 0.25)),
        vx(-1.0, 1.0, 0.0, rgba(1.0, 0.0, 0.0, 0.25)), vx(1.0, 1.0, 0.0, rgba(1.0, 0.0, 0.0, 0.25)),
        // 31: opaque blue over the whole target
        vx(-1.0, -1.0, 0.0, rgba(0.0, 0.0, 1.0, 1.0)), vx(1.0, -1.0, 0.0, rgba(0.0, 0.0, 1.0, 1.0)),
        vx(-1.0, 1.0, 0.0, rgba(0.0, 0.0, 1.0, 1.0)), vx(1.0, 1.0, 0.0, rgba(0.0, 0.0, 1.0, 1.0)),
        // 35: (unused)
        vx(0.0, 0.0, 0.0, col), vx(0.0, 0.0, 0.0, col), vx(0.0, 0.0, 0.0, col), vx(0.0, 0.0, 0.0, col), vx(0.0, 0.0, 0.0, col),
    ]
    for i in 0..40 {
        vb.set(i, &quads[i])
    }
    var ta: Texture = gpu.texture(&dev, W, W, gpu.Format.F32x4).unwrap()
    var tb: Texture = gpu.texture(&dev, W, W, gpu.Format.F32x4).unwrap()
    var bytes: [u8; 4096] = [0; 4096]
    var sp = paint.load(&mut dev)
    var sl = look.load(&mut dev)
    var ss = store.load(&mut dev)
    var sk = peek.load(&mut dev)
    let full = P { base: 0, inst: 0, size: simd<f32, 2>.from([16.0, 16.0]) }
    // `draw nowhere`: a draw with no target on a device with no window,
    // which ends the program saying so (test/gpu/run.sh holds it to that)
    var arg: [u8; 16] = [0; 16]
    if env.arg(1, &mut arg).unwrap_or(0) == 7 {
        sp.bind(pk = &full, vs = &vb)
        sp.draw(put, solid, vertices = 6)
        await dev.submit()
        let _ = sink.print(&mut o, "draw: drew with nowhere to draw\n")
        host.end(0)
    }

    // fill
    if !dev.target(&ta) {
        let _ = sink.print(&mut e, "draw: an f32x4 texture refused as a target\n")
        host.end(1)
    }
    sp.bind(pk = &full, vs = &vb)
    sp.draw(put, solid, instances = 1, vertices = 6, topology = TriangleList)
    await dev.submit()
    ta.read_texture(&mut dev, &mut bytes)
    var same: u32 = 0
    for y in 0..W {
        for x in 0..W {
            if px(&bytes, W, x, y, 0) == float.f32_bits(0.25) && px(&bytes, W, x, y, 1) == float.f32_bits(0.5) &&
                px(&bytes, W, x, y, 2) == float.f32_bits(0.75) && px(&bytes, W, x, y, 3) == float.f32_bits(1.0) {
                same += 1
            }
        }
    }
    line(&mut o, "exact", "fill")
    let _ = sink.print(&mut o, " {} of {}", same, W * W)
    end(&mut o)

    // where: each pixel's centre, the depth of a quad at 0.5
    sp.bind(pk = &P { base: 10, inst: 0, size: full.size })
    sp.draw(put, where_, vertices = 4, topology = TriangleStrip)
    await dev.submit()
    ta.read_texture(&mut dev, &mut bytes)
    var centred: u32 = 0
    for y in 0..W {
        for x in 0..W {
            if px(&bytes, W, x, y, 0) == float.f32_bits(x as f32 + 0.5) && px(&bytes, W, x, y, 1) == float.f32_bits(y as f32 + 0.5) {
                centred += 1
            }
        }
    }
    line(&mut o, "exact", "where")
    let _ = sink.print(&mut o, " {} of {} depth {}", centred, W * W, px(&bytes, W, 3, 9, 2))
    end(&mut o)

    // up: a new frame clears the target; the top half's strip
    sp.bind(pk = &P { base: 6, inst: 0, size: full.size })
    sp.draw(put, solid, vertices = 4, topology = TriangleStrip)
    await dev.submit()
    ta.read_texture(&mut dev, &mut bytes)
    rows(&mut o, &bytes, "up")

    // smooth: u = clip x at each pixel centre, (x + 0.5) / 8 - 1; and the instance
    sp.bind(pk = &P { base: 10, inst: 0, size: full.size })
    sp.draw(put, smooth, vertices = 4, topology = TriangleStrip)
    await dev.submit()
    ta.read_texture(&mut dev, &mut bytes)
    line(&mut o, "ulp 4", "smooth")
    for x in 0..W {
        let _ = sink.print(&mut o, " {}", px(&bytes, W, x, 7, 0))
    }
    end(&mut o)
    var want = true
    for x in 0..W {
        let u = (x as f32 + 0.5) / 8.0 - 1.0
        let d = px(&bytes, W, x, 7, 0) as i64 - float.f32_bits(u) as i64
        if d > 4 || d < -4 {
            want = false
        }
    }
    line(&mut o, "exact", "smooth.linear")
    let _ = sink.print(&mut o, " {}", if want { 1 as u32 } else { 0 })
    end(&mut o)

    // points
    sp.bind(pk = &P { base: 18, inst: 0, size: full.size })
    sp.draw(put, solid, vertices = 4, topology = PointList)
    await dev.submit()
    ta.read_texture(&mut dev, &mut bytes)
    line(&mut o, "exact", "points")
    for y in 0..W {
        for x in 0..W {
            if px(&bytes, W, x, y, 0) != 0 {
                let _ = sink.print(&mut o, " {},{}", x, y)
            }
        }
    }
    end(&mut o)

    // lines: a list across row 5, a strip down column 2 and along row 13
    sp.bind(pk = &P { base: 22, inst: 0, size: full.size })
    sp.draw(put, solid, vertices = 2, topology = LineList)
    sp.bind(pk = &P { base: 24, inst: 0, size: full.size })
    sp.draw(put, solid, vertices = 3, topology = LineStrip)
    await dev.submit()
    ta.read_texture(&mut dev, &mut bytes)
    rows(&mut o, &bytes, "lines")

    // blend: blue, then a quarter of red over it
    sp.bind(pk = &P { base: 31, inst: 0, size: full.size })
    sp.draw(put, solid, vertices = 4, topology = TriangleStrip)
    sp.bind(pk = &P { base: 27, inst: 0, size: full.size })
    sp.draw(put, solid, vertices = 4, topology = TriangleStrip, blend = true)
    await dev.submit()
    ta.read_texture(&mut dev, &mut bytes)
    line(&mut o, "exact", "blend")
    for c in 0..4 {
        let _ = sink.print(&mut o, " {}", px(&bytes, W, 6, 6, c))
    }
    end(&mut o)

    // depth: red at 0.5 and green at 0.25, either order with depth (green
    // wins), then green and red without (red, the later, wins)
    sp.bind(pk = &P { base: 10, inst: 0, size: full.size })
    sp.draw(put, solid, vertices = 4, topology = TriangleStrip, depth = true)
    sp.bind(pk = &P { base: 14, inst: 0, size: full.size })
    sp.draw(put, solid, vertices = 4, topology = TriangleStrip, depth = true)
    await dev.submit()
    ta.read_texture(&mut dev, &mut bytes)
    let d1 = px(&bytes, W, 4, 4, 1)
    sp.bind(pk = &P { base: 14, inst: 0, size: full.size })
    sp.draw(put, solid, vertices = 4, topology = TriangleStrip, depth = true)
    sp.bind(pk = &P { base: 10, inst: 0, size: full.size })
    sp.draw(put, solid, vertices = 4, topology = TriangleStrip, depth = true)
    await dev.submit()
    ta.read_texture(&mut dev, &mut bytes)
    let d2 = px(&bytes, W, 4, 4, 1)
    sp.bind(pk = &P { base: 14, inst: 0, size: full.size })
    sp.draw(put, solid, vertices = 4, topology = TriangleStrip)
    sp.bind(pk = &P { base: 10, inst: 0, size: full.size })
    sp.draw(put, solid, vertices = 4, topology = TriangleStrip)
    await dev.submit()
    ta.read_texture(&mut dev, &mut bytes)
    line(&mut o, "exact", "depth")
    let _ = sink.print(&mut o, " green {} {} red {}", d1, d2, px(&bytes, W, 4, 4, 0))
    end(&mut o)

    // sample: a 4 x 4 texture of unorm8 texels, nearest, onto a 4 x 4 target
    var img: Texture = gpu.texture(&dev, 4, 4, gpu.Format.U8x4).unwrap()
    var tex: [u8; 64] = [0; 64]
    for i in 0..16 {
        tex[4 * i] = (i * 16) as u8
        tex[4 * i + 1] = (255 - i * 16) as u8
        tex[4 * i + 2] = (i * 8 + 1) as u8
        tex[4 * i + 3] = 255
    }
    img.fill(&mut dev, &tex)
    var small: Texture = gpu.texture(&dev, 4, 4, gpu.Format.F32x4).unwrap()
    var nearest = gpu.sampler(&dev, false).unwrap()
    let _ = dev.target(&small)
    sl.bind(pk = &P { base: 10, inst: 0, size: simd<f32, 2>.from([4.0, 4.0]) }, vs = &vb, img = &img, near = &nearest)
    sl.draw(put, tex, vertices = 4, topology = TriangleStrip)
    await dev.submit()
    var sbytes: [u8; 256] = [0; 256]
    small.read_texture(&mut dev, &mut sbytes)
    line(&mut o, "ulp 1", "sample")
    for i in 0..16 {
        for c in 0..4 {
            let _ = sink.print(&mut o, " {}", px(&sbytes, 4, i % 4, i / 4, c))
        }
    }
    end(&mut o)

    // storage: textures a compute stage writes, read back; one it reads
    var fo: Texture = gpu.texture(&dev, 4, 4, gpu.Format.F32x4).unwrap()
    var uo: Texture = gpu.texture(&dev, 4, 4, gpu.Format.U32).unwrap()
    ss.bind(fo = &fo, uo = &uo)
    ss.dispatch(run, groups = 1)
    var got: Buffer<simd<f32, 4>> = gpu.buffer<simd<f32, 4>>(&dev, 16, Usage.Storage).unwrap()
    sk.bind(src = &img, got = &mut got)
    sk.dispatch(run, groups = 1)
    await sk.readback(&got)
    fo.read_texture(&mut dev, &mut sbytes)
    line(&mut o, "exact", "storage.f32x4")
    for i in 0..16 {
        for c in 0..4 {
            let _ = sink.print(&mut o, " {}", px(&sbytes, 4, i % 4, i / 4, c))
        }
    }
    end(&mut o)
    var ubytes: [u8; 64] = [0; 64]
    uo.read_texture(&mut dev, &mut ubytes)
    line(&mut o, "exact", "storage.u32")
    for i in 0..16 {
        let k = 4 * i
        let _ = sink.print(&mut o, " {}", ubytes[k] as u32 | (ubytes[k + 1] as u32) << 8 | (ubytes[k + 2] as u32) << 16 | (ubytes[k + 3] as u32) << 24)
    }
    end(&mut o)
    line(&mut o, "ulp 1", "storage.read")
    let gv = got.values()
    for i in 0..16 {
        let a = gv[i].to_array()
        for c in 0..4 {
            let _ = sink.print(&mut o, " {}", float.f32_bits(a[c]))
        }
    }
    end(&mut o)

    // two targets in one frame, a submit() between the draws
    let _ = dev.target(&ta)
    sp.bind(pk = &P { base: 6, inst: 0, size: full.size })
    sp.draw(put, solid, vertices = 4, topology = TriangleStrip)
    sp.submit()
    let _ = dev.target(&tb)
    sp.bind(pk = &P { base: 0, inst: 0, size: full.size })
    sp.draw(put, solid, instances = 2, vertices = 6, topology = TriangleList)
    await dev.submit()
    ta.read_texture(&mut dev, &mut bytes)
    rows(&mut o, &bytes, "two.a")
    tb.read_texture(&mut dev, &mut bytes)
    rows(&mut o, &bytes, "two.b")

    dev.target_window()
    vb.release()
    got.release()
    ta.release_texture()
    tb.release_texture()
    img.release_texture()
    small.release_texture()
    fo.release_texture()
    uo.release_texture()
    nearest.release_sampler()
    dev.close()
    0
}
