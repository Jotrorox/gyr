# ZIP and TAR archives

Add `archive = { lib = "archive" }` under `[deps]` in the application's
`gyr.toml`, or point to a checkout with `archive = { path = "../lib/archive" }`.
The library runs on native hosts and WebAssembly. It uses Gyr's data stacks,
`std.encoding.flate` and `std.math.crc32`. It performs no filesystem I/O.

## Build and read a bundle

```gyr
use archive
use std.str

fn main() {
    var w = archive.zip_writer()
    archive.add_dir(&mut w, "levels").unwrap()
    archive.add_file(&mut w, "levels/1.txt", "start here", 6).unwrap()
    archive.add_file(&mut w, "version", "1").unwrap()
    let bytes = archive.finish(&mut w).unwrap()

    let r = archive.open(bytes).unwrap()
    var index = archive.new_index()
    let total = archive.build_index(&mut index, &r, 1000, 16 * 1024 * 1024).unwrap()
    assert(total == 11)

    let level = archive.lookup(&index, "levels/1.txt").unwrap()
    var text: [u8; >..] = []
    let n = archive.read(&r, level, &mut text, 4096).unwrap()
    assert(n == 10 && str.eq(&text, "start here"))

    let version = archive.lookup(&index, "version").unwrap()
    assert(str.eq(archive.view(&r, version).unwrap(), "1"))
}
```

To save the finished bytes, use `std.os.file.write_all` or
`std.os.file.write_atomic`. To load a file, use `std.os.file.read_to` and
pass the resulting slice to `archive.open`. Keep that input alive and
unchanged while using the reader, its entries, index or borrowed views.

## Writing

Choose `archive.zip_writer()` or `archive.tar_writer()`. Entries appear
in the order added. Output is deterministic for the same inputs.
`add_file` defaults to mode 0644 and `add_dir` to 0755, both with Unix
time zero. Omit the trailing slash even for directories. For an executable
or a backup with known permissions and timestamps, pass metadata directly.

```gyr
let meta = archive.Metadata { kind: archive.Kind.File, mode: 0x1ED, mtime: 1700000000 }
archive.add(&mut w, "bin/tool", binary, meta)?
```

- The final optional argument of `add` and `add_file` is the compression
  level. Zero (the default) stores the bytes verbatim. ZIP levels 1–9 use
  raw DEFLATE with a 32 KiB window. TAR requires zero. For `.tar.gz`, use
  `std.encoding.flate.gzip_compress` on the finished TAR and
  `gzip_decompress` before opening it.
- `mode` holds the low 12 permission bits and `mtime` is signed Unix
  seconds. A directory has kind `Directory` and an empty payload.
- `finish` writes the directory or end markers and returns a slice owned by
  the writer. Calling it again returns the same bytes. Adding another
  member returns `Error.Finished`.

## Reading

`open` recognizes ZIP signatures and checks the end directory or a TAR
header. `open_as(bytes, archive.Format.Tar)` and `Format.Zip` select a
format explicitly. `format(&r)` reports the selected format. Validation
is incremental. Walk to `None` to check every header and the archive end.
Read each ZIP payload to verify its CRC.

```gyr
use archive

fn unpack_size(bytes: &[u8], limit: usize) -> Result<usize, archive.Error> {
    var r = archive.open(bytes)?
    var name: [u8; >..<] = []
    var total: usize = 0
    loop {
        let item = match archive.next(&mut r, &mut name)? {
            Some(e) => e,
            None => break,
        }
        var data: [u8; >..] = []
        total += archive.read(&r, item, &mut data, limit - total)?
    }
    Ok(total)
}
```

- `next` replaces the name and returns an `Option<Entry>`. Each entry
  holds `meta`, the payload `offset`, uncompressed `size`, stored length
  `packed`, ZIP `method` (0 or 8) and `crc`. TAR sets the last two to zero.
  Keep entries for later use with the same reader.
- `find(&r, path)` scans from the start for the first exact byte match,
  leaving the cursor alone. Missing names return `Error.NotFound`.
- `build_index(&mut index, &r, max_entries, max_bytes)` scans all headers,
  copies names and sorts entries for binary search. It counts directories
  toward the entry limit and returns the sum of declared uncompressed
  sizes. Duplicate normalized paths return `Error.DuplicatePath`. On
  failure the index is empty. `lookup` works without reading payloads.
- `view` borrows a TAR or stored ZIP payload after bounds and ZIP CRC
  checks. Compressed entries return `Error.Unsupported`. `read` appends
  at most the requested number of bytes and returns the number appended.
  Errors leave the destination unchanged.
- The complete archive must fit in memory. Writers hold the accumulated
  output and ZIP central directory. A DEFLATE read uses scratch space up
  to the uncompressed member size before appending verified bytes.
  Data-stack exhaustion during checked growth, oversized fields and
  exceeded budgets return `Error.Limit`.

## Compatibility and paths

ZIP supports single-disk archives, ZIP64 sizes, offsets and entry counts,
optional data descriptor signatures, and archive and entry comments on
input. Names written are UTF-8. Legacy names without the UTF-8 flag are
read as bytes. Unix permissions and signed 32-bit extended modification
times are preserved. Other times use the DOS clock interpreted as UTC,
clamped to 1980–2107 at two-second precision. Encryption, split archives
and compression methods other than store and DEFLATE are unsupported.

TAR writes USTAR with PAX extensions when needed and two trailing zero
blocks. The reader also accepts V7 headers, GNU long names and base-256
numbers, PAX path, size and modification time, and global modification
time. Fractional seconds truncate toward zero. TAR checksums cover
headers only. The reader requires both end blocks and permits additional
zero padding. Links, special files and sparse entries are unsupported.
Ownership, extended attributes and comments are outside the metadata model.

`safe_path` checks a relative slash-separated archive name. Empty names
or components, `.`, `..`, NUL, backslash and colon are rejected. Readers
strip leading `./` prefixes and a directory's final slash. TAR skips the
root directory entry. Treat names and modes as untrusted when restoring
files. The application controls destination containment, existing
symlinks, platform-specific filename rules, collisions and permission
policy. The library never creates paths from archive contents.

Run `./test/run.sh archive` for the native tests and two-way interoperability
checks with Python's `zipfile` and `tarfile` when Python 3 is available.
