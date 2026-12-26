// Exercise the generated ABI with an independent WebAssembly engine.
// node check.cjs DIR, after run.sh has built each module in DIR.
const assert = require("node:assert/strict");
const fs = require("node:fs");
const path = require("node:path");

function moduleFor(name) {
    const bytes = fs.readFileSync(path.join(process.argv[2], name + ".wasm"));
    assert(WebAssembly.validate(bytes), name);
    return new WebAssembly.Module(bytes);
}

function pure(name) {
    const mod = moduleFor(name);
    assert.deepEqual(WebAssembly.Module.imports(mod), []);
    return new WebAssembly.Instance(mod).exports;
}

// Every vector boundary, all short tails, unaligned starts and two
// sentinel bytes outside the slice. An in-bounds memory address can
// still be out of bounds for the slice passed to a function.
for (const name of ["bytes", "bytes_size"]) {
    const e = pure(name);
    const p = e.__heap_base.value + 5;
    const memory = new Uint8Array(e.memory.buffer);
    for (let n = 0; n <= 130; n++) {
        const view = memory.subarray(p - 1, p + n + 1);
        for (let i = 0; i < view.length; i++) view[i] = i * 31 + n;
        view[0] = view[n + 1] = 97;
        const expected = view.slice();
        const b = view[n >> 1];
        assert.equal(e.count_byte(p, n, b), expected.slice(1, -1).filter(x => x === b).length);
        e.uppercase_ascii(p, n);
        for (let i = 1; i <= n; i++) if (expected[i] >= 97 && expected[i] <= 122) expected[i] -= 32;
        assert.deepEqual(view, expected);
    }
}
for (const name of ["forward", "forward_size"]) {
    const e = pure(name);
    for (let i = 0; i < 80; i++) {
        assert.equal(e.chunks(e.__heap_base.value, i), i % 16);
        assert.equal(e.reset(i, 17), Math.min(i, 17));
    }
}
for (const name of ["guards", "guards_size"]) {
    const e = pure(name);
    const p = e.__heap_base.value;
    new Uint8Array(e.memory.buffer).fill(7, p, p + 64);
    assert.equal(e.changed_index(p, 17, 0), 7);
    assert.equal(e.changed_slice(p, 17, 0), 7);
    assert.equal(e.overshoot(p, 17), 7);
    assert.throws(() => e.changed_index(p, 16, 0), WebAssembly.RuntimeError);
    assert.throws(() => e.changed_slice(p, 16, 0), WebAssembly.RuntimeError);
    assert.throws(() => e.short_guard(p, 15, 0), WebAssembly.RuntimeError);
    assert.throws(() => e.wrapped(p, 16, 17), WebAssembly.RuntimeError);
    assert.throws(() => e.overshoot(p, 16), WebAssembly.RuntimeError);
    assert.equal(e.wide_step(p, 16, 1), 1);
    assert.equal(e.exit_index(p, 17, 1), 17);
    assert.equal(e.exit_width(p, 17, 1), 1);
    assert.throws(() => e.wide_step(p, 17, 1), WebAssembly.RuntimeError);
    assert.throws(() => e.exit_index(p, 3, 3), WebAssembly.RuntimeError);
    assert.throws(() => e.exit_width(p, 0, 0), WebAssembly.RuntimeError);
}

// Inspect the exported memory before the first call. Compare the raw
// and bulk-initialized layouts, including padding and relocated slices.
const uncompressed = pure("repeat_raw");
for (const name of ["repeated", "repeat_speed"]) {
    const e = pure(name);
    assert.deepEqual(new Uint8Array(e.memory.buffer), new Uint8Array(uncompressed.memory.buffer));
    assert.equal(e.main(), 0);
    const mem = new Uint8Array(e.memory.buffer);
    mem[e.bytes()] = 42;
    assert.equal(mem[e.bytes() + 1], 0xA7);
    assert.equal(mem[e.bytes() + 2002], 0xA7);
}

const entry = pure("entry");
const data = entry.__heap_base.value;
assert.deepEqual(entry.main(data, 7, 3), [data + 3, 4]);
assert.deepEqual(entry.main(data, 7, 7), [data + 7, 0]);
assert.throws(() => entry.main(data, 7, 8), WebAssembly.RuntimeError);

let tags = 0;
const boundary = new WebAssembly.Instance(moduleFor("boundary"), {
    env: {read_tag() {
        tags++;
        if (tags === 3) {
            fields.set([7, 9]);
            boundary.reverse(pair, pair);
        }
        return tags === 2 ? 0x1234fe : 1;
    }}
}).exports;
assert.equal(boundary.next_tag(), -2);
assert.equal(tags, 2);
const pair = boundary.__heap_base.value;
const fields = new Uint32Array(boundary.memory.buffer, pair, 2);
fields.set([11, 99]);
boundary.reverse(pair, pair);
assert.deepEqual([...fields], [99, 11]);
assert.equal(boundary.keep(pair), 110);
assert.deepEqual([...fields], [9, 7]);
assert.deepEqual(boundary.main(pair, 8), [pair, 8]);
assert.equal(pure("roots").main(), 18);

for (const name of ["fill", "fill_speed"]) {
    const e = pure(name);
    const start = e.__heap_base.value + 8;
    for (const [fn, type, len, value] of [
        ["ones", Uint32Array, 100, 0xffffffff],
        ["mask", BigUint64Array, 32, 0x8181818181818181n],
        ["mixed", BigUint64Array, 32, 0x12345678aaaaaaaan],
        ["repeat", Uint16Array, 100, 0x24ac]
    ]) {
        const bytes = new Uint8Array(e.memory.buffer);
        const values = new type(bytes.buffer, start, len);
        bytes.fill(0x7f, start - 1, start + values.byteLength + 1);
        e[fn](start, value);
        assert(values.every(x => x === value), fn);
        assert.equal(bytes[start - 1], 0x7f);
        assert.equal(bytes[start + values.byteLength], 0x7f);
    }
}

const add = pure("add");
assert.equal(add.add(-1, 3), 2);
assert.throws(() => add.checked(-1, 3), WebAssembly.RuntimeError);
assert.equal(add.checked(17, 25), 42);

const choice = pure("select");
assert.equal(choice.smaller(-7, 42), -7);
assert.equal(choice.smaller(42, -7), -7);
assert.equal(choice.pick(1, -0, 3.25), -0);
assert.equal(choice.pick(0, NaN, 3.25), 3.25);
assert.equal(choice.guarded(1, 0), 42);
assert.equal(choice.guarded(0, 7), 6);
assert.throws(() => choice.guarded(0, 0), WebAssembly.RuntimeError);
assert.equal(choice.step(-1, 0.25), 2.5);
assert.equal(choice.count(), 1);
assert.equal(choice.step(0, 0.75), -0.5);
assert.equal(choice.count(), 3);

for (const name of ["match", "match_size", "match_debug"]) {
    const m = pure(name);
    for (let x = -10; x < 60; x++) {
        assert.equal(m.decide(x), [111, 92, 91, -1, 94, 20, 93][x - 42] ?? -1);
        assert.equal(m.translate(x), x >= -2 && x <= 2 ? x + 13 : 0);
    }
    assert.equal(m.translate(-2147483648), 0);
    assert.equal(m.translate(2147483647), 0);
    assert.equal(m.wide(4n), 50);
    assert.equal(m.wide(0x100000004n), 0);
    const p = m.__heap_base.value;
    const ops = new Uint8Array(m.memory.buffer, p, 512);
    let value = 0;
    for (let i = 0; i < ops.length; i++) {
        ops[i] = (i * 13 + 19) % 7;
        const x = ops[i];
        value = [value, value * 5, value + 1, value - 2, value + 3, value * 4, value][x] | 0;
    }
    assert.equal(m.sequence(p, ops.length), value);
}

// Check the Preview 1 subscription layout through three reallocations,
// removing by user data and adding a timeout after the last descriptor.
{
    const queued = Array.from({length: 80}, (_, i) => i + 1);
    let calls = 0;
    const app = new WebAssembly.Instance(moduleFor("poll"), {wasi_snapshot_preview1: {
        proc_exit(code) { assert.fail("unexpected exit " + code); },
        poll_oneoff(sub, events, count, n) {
            const v = new DataView(app.memory.buffer);
            if (calls > 0) queued[2] = queued.pop();
            assert.equal(count, queued.length + (calls === 2 ? 1 : 0));
            assert(events >= sub + 48 * count);
            for (const id of queued) {
                assert.equal(v.getBigUint64(sub, true), BigInt(id));
                assert.equal(v.getUint8(sub + 8), 1);
                assert.equal(v.getInt32(sub + 16, true), id - 1);
                sub += 48;
            }
            if (calls === 2) {
                assert.equal(v.getUint8(sub + 8), 0);
                assert.equal(v.getBigUint64(sub + 24, true), 250000n);
            }
            v.setUint32(n, 0, true);
            calls++;
            return 0;
        }
    }}).exports;
    assert.equal(app.queued(1), 0);
    assert.equal(calls, 3);
}

// Model a Preview 1 runner that writes just three bytes per call.
{
    const exit = new Error("proc_exit");
    let text = "";
    const app = new WebAssembly.Instance(moduleFor("trap"), {wasi_snapshot_preview1: {
        proc_exit(code) {
            assert.equal(code, 1);
            throw exit;
        },
        fd_write(fd, ptr, count, written) {
            assert.equal(fd, 2);
            assert.equal(count, 1);
            const v = new DataView(app.memory.buffer);
            const at = v.getUint32(ptr, true);
            const n = Math.min(3, v.getUint32(ptr + 4, true));
            text += Buffer.from(app.memory.buffer, at, n).toString();
            v.setUint32(written, n, true);
            return 0;
        }
    }}).exports;
    assert.throws(() => app._start(), e => e === exit);
    assert.match(text, /^gyr: trap: stale at text\+0x[0-9a-f]{8}\n$/);
}

for (const name of ["bits", "bits_debug"]) {
    const b = pure(name);
    for (let x = 0; x < 256; x++) {
        assert.equal(b.ones(x), x.toString(2).split("1").length - 1);
        assert.equal(b.trailing(x), x ? 31 - Math.clz32(x & -x) : 8);
    }
    for (const x of [0, -1, 1, 127, 256, 32768, 0x81000001, 0x1234fedc]) {
        assert.equal(b.leading(x), Math.clz32(x & 65535) - 16);
        assert.equal(b.prefix(x), Math.clz32(x));
        assert.equal(b.left(x), (x << 9) | (x >>> 23));
        assert.equal(b.merge(x, ~x), (x << 9) | (~x >>> 23));
        assert.equal(b.arithmetic(x), (x >> 7) | (x << 25));
    }
    for (const x of [0n, 1n, 1n << 63n, 0x123456789abcdef0n, (1n << 64n) - 1n]) {
        const binary = x.toString(2);
        assert.equal(b.high(x), x ? 64 - binary.length : 64);
        assert.equal(b.low(x), x ? binary.length - 1 - binary.lastIndexOf("1") : 64);
        assert.equal(b.weight(x), binary.split("1").length - 1);
        assert.equal(b.right(x), BigInt.asIntN(64, (x >> 27n) | (x << 37n)));
    }
}

for (const name of ["bind", "bind-wasi"]) {
    const mod = moduleFor(name);
    assert.deepEqual(WebAssembly.Module.imports(mod), [{module: "env", name: "transform", kind: "function"}]);
    const api = new WebAssembly.Instance(mod, {env: {transform: (x, n) => x * n}}).exports;
    assert.equal(api.apply(1.25, 4), 5);
    assert.equal(api.wasi(), name === "bind-wasi" ? 1 : 0);
    assert.equal(api.lanes(), name === "bind-wasi" ? 1 : 16);
}

const imported = moduleFor("import");
assert.deepEqual(WebAssembly.Module.imports(imported), [{module: "js", name: "visit", kind: "function"}]);
const app = new WebAssembly.Instance(imported, {js: {
    visit(n, callback) {
        const table = app.__indirect_function_table;
        assert.equal(table.get(0), null);
        assert.equal(table.get(callback), app.twice);
        return table.get(callback)(n);
    }
}}).exports;
assert.equal(app.main(), 42);
assert.equal(app.square(7), 49);

// Function and memory imports inhabit separate index spaces.
const external = moduleFor("external");
assert.deepEqual(WebAssembly.Module.imports(external), [
    {module: "js", name: "visit", kind: "function"},
    {module: "env", name: "memory", kind: "memory"}
]);
const supplied = new WebAssembly.Memory({initial: 2, maximum: 3});
const withMemory = new WebAssembly.Instance(external, {
    env: {memory: supplied},
    js: {visit(n, cb) { return withMemory.__indirect_function_table.get(cb)(n); }}
}).exports;
assert.equal(withMemory.memory, supplied);
assert.equal(withMemory.main(), 42);
assert.equal(withMemory.square(7), 49);
for (const limits of [{initial: 1, maximum: 3}, {initial: 2, maximum: 4}]) {
    const memory = new WebAssembly.Memory(limits);
    assert.throws(() => new WebAssembly.Instance(external, {env: {memory}, js: {visit() {}}}),
        WebAssembly.LinkError);
}
const fresh = new WebAssembly.Memory({initial: 1});
const loaded = new WebAssembly.Instance(moduleFor("imported_data"), {env: {memory: fresh}}).exports;
assert.equal(loaded.memory, fresh);
assert.equal(new DataView(fresh.buffer).getUint32(loaded.table(), true), 0x11223344);
const capped = pure("pages");
assert.equal(capped.memory.buffer.byteLength, 2 * 65536);
assert.equal(capped.main(), 0);
assert.equal(capped.memory.buffer.byteLength, 3 * 65536);
assert.equal(capped.grow(1), -1);

for (const name of ["data", "unpacked"]) {
    const app = pure(name);
    const v = new DataView(app.memory.buffer);
    assert.equal(v.getUint8(app.first()), 65);
    assert.equal(v.getUint8(app.last()), 90);
    assert.equal(v.getUint32(app.table(), true), 0x11223344);
    assert.equal(v.getUint32(app.table() + 260, true), 0x55667788);
    assert(new Uint8Array(app.memory.buffer, app.table() + 4, 256).every(n => n === 0));
    assert.equal(app.main(), 0);
}

for (const name of ["frames", "frames_checked", "frames_debug"]) {
    const e = pure(name);
    assert.equal(e.memory.buffer.byteLength, 34 * 65536);
    assert.equal(e.main(), 0);
    for (const i of [0, 1, 200000, 1099999]) assert.equal(e.combined(i), 41);
}
const recurse = pure("recurse");
for (let i = 0; i < 32; i++) assert.equal(recurse.sum(10), 55);
assert.throws(() => recurse.sum(800), WebAssembly.RuntimeError);

const layout = pure("layout");
assert.equal(layout.pages(), 1);
assert.equal(layout.base(), layout.__heap_base.value);
assert.equal(layout.main(), 0);
const before = layout.pages();
assert.equal(layout.grow(2), before);
assert.equal(layout.memory.buffer.byteLength, (before + 2) * 65536);
assert.equal(layout.grow(-1), -1);

// A slice is an address and length, a record result goes through
// the leading output pointer, and an unaligned address is legal.
const crc = pure("crc");
const p = crc.__heap_base.value;
const bytes = new Uint8Array(crc.memory.buffer);
bytes.set(Buffer.from("123456789"), p + 1);
assert.equal(crc.gyr_crc32(p + 1, 9) >>> 0, 0xcbf43926);
assert.equal(crc.gyr_crc32_calls(), 1);
assert.equal(crc.gyr_crc32_last() >>> 0, 0xcbf43926);
crc.gyr_split(p + 16, 0x98765432);
const view = new DataView(crc.memory.buffer);
assert.equal(view.getUint16(p + 16, true), 0x5432);
assert.equal(view.getUint32(p + 20, true), 0x9876);
assert.equal(crc.gyr_add8(0x1ff, 2), 1);
assert.throws(() => crc.gyr_div(0, 0), WebAssembly.RuntimeError);

// Check signed and unsigned boundaries with exact BigInt arithmetic.
// In particular an overflowing i64 product can itself equal INT64_MIN.
const arithmetic = {
    add: (a, b) => a + b,
    sub: (a, b) => a - b,
    mul: (a, b) => a * b,
    div: (a, b) => b === 0n ? null : a / b
};
for (const mode of ["debug", "size", "speed"]) {
    const e = pure(mode);
    const p = e.__heap_base.value + 8;
    const view = new DataView(e.memory.buffer);
    for (const bits of [8, 16, 32]) {
        view.setBigUint64(p, 0xababababababababn, true);
        const x = 0xffeeddcc8899aaffn;
        e["put" + bits](p, x);
        const mask = (1n << BigInt(bits)) - 1n;
        assert.equal(view.getBigUint64(p, true), (0xababababababababn & ~mask) | (x & mask));
        assert.equal(e["widen_u" + bits](p), BigInt.asUintN(bits, x));
        assert.equal(e["widen_i" + bits](p), BigInt.asIntN(bits, x));
    }
    assert.equal(e.sign_first(p), 0xffffffffn);
    for (const [name, fn] of Object.entries(e)) {
        const match = /^([iu])(8|16|32|64)_(add|sub|mul|div)$/.exec(name);
        if (!match) continue;
        const bits = Number(match[2]);
        const normalize = match[1] === "i" ? BigInt.asIntN : BigInt.asUintN;
        const low = match[1] === "i" ? -(1n << BigInt(bits - 1)) : 0n;
        const high = low + (1n << BigInt(bits)) - 1n;
        const edges = [low, low + 1n, -2n, -1n, 0n, 1n, 2n, 3n, high / 2n, high - 1n, high]
            .map(x => normalize(bits, x));
        for (const a of edges) {
            for (const b of edges) {
                const expected = arithmetic[match[3]](a, b);
                const run = () => fn(bits === 64 ? a : Number(a), bits === 64 ? b : Number(b));
                const label = mode + " " + name + "(" + a + ", " + b + ")";
                if (expected === null || expected < low || expected > high) {
                    assert.throws(run, WebAssembly.RuntimeError, label);
                } else {
                    assert.equal(normalize(bits, BigInt(run())), expected, label);
                }
            }
        }
    }
    assert.equal(e.i32_rem(-17, 7), -3);
    assert.equal(e.u32_rem(-1, 7), 3);
    assert.throws(() => e.i32_rem(-2147483648, -1), WebAssembly.RuntimeError);
    assert.throws(() => e.u32_rem(1, 0), WebAssembly.RuntimeError);
    assert.equal(e.i64_shr(-17n, 2), -5n);
    assert.throws(() => e.i64_shr(1n, 64), WebAssembly.RuntimeError);
    assert.equal(e.u64_wrap(-1n, -1n), 2n);
    assert.equal(e.to_i8(-Infinity), -128);
    assert.equal(e.to_i8(490.25), 127);
    assert.equal(e.to_i8(NaN), 0);
    assert.equal(e.to_u32(Infinity), -1);
    assert.equal(e.to_u32(-1.25), 0);
    assert.equal(e.to_i64(-Infinity), -(1n << 63n));
    assert.equal(e.to_i64(NaN), 0n);
    assert.equal(e.scale(2.5, 0.5), 1.375);
    assert.equal(e.high_byte(0xdeadbeef), 0xde);
}
assert.equal(WebAssembly.Module.customSections(moduleFor("debug"), "name").length, 1);
assert.equal(WebAssembly.Module.customSections(moduleFor("stripped"), "name").length, 0);
for (const name of ["simd", "scalar", "lanes", "files", "hello", "stacks", "async"]) moduleFor(name);

// Compare SIMD and scalar lowering against a third implementation,
// including unaligned slices, a vector boundary, and a partial tail.
for (const name of ["vectors", "portable"]) {
    const app = pure(name);
    assert.equal(app.width(), name === "vectors" ? 16 : 1);
    const p = app.__heap_base.value + 1;
    const bytes = new Uint8Array(app.memory.buffer);
    for (const kind of ["8", "16", "32", "64", "f32", "f64"]) {
        const width = Number(kind.replace("f", "")) / 8;
        const at = bytes.length - width;
        for (let i = 0; i < width; i++) bytes[at + i] = 0x81 + 3 * i;
        const repeat = app["repeat" + kind];
        repeat(at, p, 16 / width);
        for (let i = 0; i < 16; i++) assert.equal(bytes[p + i], bytes[at + i % width]);
        assert.throws(() => repeat(at + 1, p, 16 / width), WebAssembly.RuntimeError);
    }
    for (const n of [2, 17, 33, 34, 35, 67, 129]) {
        for (let i = 0; i < n; i++) bytes[p + i] = 137 * i + n;
        const q = p + n + 4;
        bytes.fill(255, q, q + n);
        app.smooth(p, n, q, n, n);
        for (let i = 0; i < n; i++) {
            const v = bytes[p + i - 1] + 2 * bytes[p + i] + bytes[p + i + 1];
            assert.equal(bytes[q + i], i && i < n - 1 ? v >> 2 : 255);
        }
        let total = 0n;
        const view = new DataView(app.memory.buffer);
        for (let i = 0; i < n; i++) {
            const v = Math.imul(0x49a298f5, i + n);
            view.setInt32(p + i * 4, v, true);
            total += BigInt(v ^ 0x7f012345);
        }
        assert.equal(app.sum_xor(p, n, 0x7f012345), total);
    }
}
