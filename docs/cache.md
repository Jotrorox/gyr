# Content-Addressed IR Cache

`src/cache.h` and `src/cache.c` implement Mote's on-disk content-addressed IR
cache (Phase 4, Task 86). It stores compiled per-module IR, public interface
summaries, and per-caller root-pattern specialisations so incremental rebuilds
skip unchanged modules and avoid recompiling unaffected specialisations.

## 1. Directory layout

Entries live under `<project_root>/.mote/cache/` with a two-hex-character
fan-out subdirectory derived from the first byte of the 256-bit cache key:

```text
<project_root>/.mote/cache/<xx>/<64-hex-sha256>.mcache
```

Fan-out keeps directory lookups fast even in large multi-hundred-module trees
and avoids quadratic filesystem directory scans.

## 2. Cache key (`cache_key_compute`)

Each cache key is a single SHA-256 digest computed over length-prefixed,
domain-separated inputs:

1. Format magic (`"MCAC"`), cache format version (`MOTE_CACHE_VERSION`), and
   optional compiler ABI tag (`compiler_tag`).
2. Module source bytes (`source`, `source_len`).
3. Imported modules' public interface digests (`struct cache_import_digest`),
   canonically sorted by `(name, digest)` so import order never perturbs the
   key. Changing only a dependency's private implementation keeps its interface
   digest unchanged and preserves downstream cache hits.
4. Target or host manifest digest (`target_digest`, with an explicit presence
   byte).
5. `mote.lock` digest (`lock_digest`, with an explicit presence byte so an
   absent lockfile never collides with an all-zero digest).
6. Optional caller root-pattern digest (`root_digest`, built with
   `cache_root_pattern_digest`). Because each caller's root specialisation
   pattern hashes into a distinct key, editing caller A invalidates only caller
   A's specialisations while caller B's cached specialisations remain hits.

## 3. On-disk entry format

All multi-byte integers are little-endian. Every `.mcache` file begins with an
88-byte fixed header followed immediately by `payload_len` payload bytes:

| Offset | Size | Field | Description |
| --- | ---: | --- | --- |
| 0 | 4 | `magic` | `"MCAC"` |
| 4 | 4 | `version` | `MOTE_CACHE_VERSION` (`1`) |
| 8 | 4 | `kind` | `CACHE_KIND_MODULE_IR` (`1`), `CACHE_KIND_SUMMARY` (`2`), or `CACHE_KIND_ROOT_SPEC` (`3`) |
| 12 | 4 | `flags` | Reserved (`0`) |
| 16 | 32 | `key` | Expected 32-byte cache key (must match filename) |
| 48 | 8 | `payload_len` | Payload byte length |
| 56 | 32 | `payload_sha256` | `SHA-256(header[0..55] \|\| payload[0..payload_len))` |
| 88 | `payload_len` | `payload` | Serialized IR, summary, or root-specialisation blob |

Structured module payloads can be packed and unpacked with
`cache_blob_encode()` / `cache_blob_decode()` (`"MBLB"` framing carrying the
module's own `interface_digest`, `ir_bytes`, `summary_bytes`, and
`root_spec_bytes`).

## 4. Tamper and cache-poisoning detection

`cache_get()` never trusts an on-disk entry blindly. Before returning
`CACHE_HIT`, it verifies:

1. Regular file type and size within `[88, MOTE_CACHE_MAX_ENTRY]`.
2. Exact magic `"MCAC"`, exact `version == MOTE_CACHE_VERSION`, valid `kind`,
   and `flags == 0`.
3. Exact file size `== 88 + payload_len` (detects both truncation and trailing
   garbage).
4. Embedded `key[32]` equals the requested lookup key (detects cross-key file
   swaps).
5. Recomputed `SHA-256(header[0..55] || payload)` equals `payload_sha256[32]`
   (detects any 1-bit corruption anywhere in the header or payload).

Any failure increments `stats.poisoned`, records a clear diagnostic in
`c->last_error` (and writes to `c->diag_fp` when configured), and returns
`CACHE_POISONED` so the caller discards the corrupt entry and recomputes
cleanly.

## 5. Atomic writes

`cache_put()` writes the complete header and payload to a unique sibling
temporary file (`.tmp.<key16>.<pid>.<seq>`) opened with `O_CREAT | O_EXCL` in
the same `<xx>` directory, closes the descriptor, and atomically publishes it
with POSIX `rename()`. On any write, close, or rename failure, the temporary
file is unlinked. Concurrent builds therefore never observe a partially written
`.mcache` file.

## 6. Telemetry and tests

`struct cache_stats` tracks `hits`, `misses`, `poisoned`, `writes`,
`bytes_read`, and `bytes_written`.

Unit tests in `test/unit/test_cache.c` verify:

- Key determinism, import-order invariance, and sensitivity to every input.
- Hit/miss accounting and structured module blob round-trips.
- Per-caller root-pattern isolation.
- Atomic replacement with zero leftover `.tmp.*` files.
- Cache poisoning detection across 8 fault modes (payload bit-flip, digest
  bit-flip, magic corruption, version corruption, payload truncation, header
  truncation, trailing byte injection, and cross-key file swap) plus clean
  recovery.
- A 100-module incremental rebuild simulation (cold build, warm rebuild,
  mid-graph implementation-only edit, and public interface change).
