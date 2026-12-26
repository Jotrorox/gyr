// run.sh supplies only its temporary directory, never the source tree.
const fs = require("node:fs");
const {WASI} = require("node:wasi");
const dir = process.env.GYR_TEST_DIR;
const wasi = new WASI({
    version: "preview1",
    args: process.argv.slice(2),
    env: {SAMPLE: "first", HELLO: "world", SSL_CERT_FILE: "inner/roots"},
    preopens: dir ? {".": dir, "/data": dir + "/top", "/data/mounted": dir + "/nested"} : {},
    returnOnExit: true
});
const mod = new WebAssembly.Module(fs.readFileSync(process.argv[2]));
const instance = new WebAssembly.Instance(mod, {wasi_snapshot_preview1: wasi.wasiImport});
process.exitCode = wasi.start(instance);
