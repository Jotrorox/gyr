// node examples/wasm_bytes/run.mjs build/bytes.wasm
import { readFile } from "node:fs/promises";

const binary = await readFile(process.argv[2] ?? "build/bytes.wasm");
const { instance } = await WebAssembly.instantiate(binary);
const { memory, __heap_base, count_byte, uppercase_ascii } = instance.exports;
const text = new TextEncoder().encode("one line\ntwo lines\nGyr & Wasm\n");
const ptr = __heap_base.value;
const needed = ptr + text.length - memory.buffer.byteLength;
if (needed > 0) memory.grow(Math.ceil(needed / 65536));

// Create the view after growing memory. Growth can replace memory.buffer.
const bytes = new Uint8Array(memory.buffer, ptr, text.length);
bytes.set(text);
console.log(count_byte(ptr, bytes.length, 10), "newlines");
uppercase_ascii(ptr, bytes.length);
process.stdout.write(new TextDecoder().decode(bytes));
