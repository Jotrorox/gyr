# Packed JSON

Use `encoding.json.packed` for JSON that ships with an application, such as a product catalog, localized messages or reference tables. The packer decodes JSON at build time and shares identical values across documents. The application reads immutable views of the embedded bytes without a heap, a parser or a startup pass.

## Build the example

From a configured Gyr checkout, run the [catalog example](../examples/jsonpack/src/main.gyr).

```sh
meson compile -C build gyr gyr-json-pack
tools/json-build.sh examples/jsonpack/data examples/jsonpack --locked -o build/catalog
build/catalog
```

This prints `Coffee costs 300 cents`. Set `OUT` to use a different Meson build directory.

After `meson install`, run `gyr-json-build FILE_OR_DIR PROJECT_DIR [gyr build options...]`. The wrapper regenerates `PROJECT_DIR/.gyr/data.jpack` before invoking `gyr build`. The usual `comptime` read records the table size and digest in the project’s `gyr.lock`.

If your project already has a build system, invoke `gyr-json-pack INPUT OUTPUT` before compiling. You can pack multiple inputs to different paths under the project and read each with `comptime io.read_bytes`. Track additions and removals as well as file edits for directory inputs. A failed conversion leaves the last successful output intact.

## Read the data

A single input file yields its JSON value directly, including an array, scalar or null. A directory yields an object mapping relative paths without the final `.json` to the corresponding documents. Paths use forward slashes. For example, `labels/en.json` becomes the key `labels/en`.

```gyr
use encoding.json.packed

const DATA: [u8] = comptime io.read_bytes(".gyr/data.jpack")

fn main() {
    let root = packed.open(&DATA).unwrap()
    let catalog = root.get("catalog")
    let size = catalog.get("sizes").index_of("medium").unwrap()
    let cents = catalog.get("prices").at(size).as_i64().unwrap()
    assert(cents == 300)
}
```

- `open(bytes)` checks the format, image size and root record. The reader checks child offsets and lengths as it follows them. Use the packer to validate source data.
- `get(key)` searches an object in logarithmic time. `len()`, `key_at(i)` and `at(i)` iterate members in UTF-8 byte order. Array access by position takes constant time and preserves input order.
- `index_of(text)` returns the first matching string position in an array. Matching is exact, including case, prefixes and embedded NULs. Non-string elements are skipped.
- Missing keys and out-of-range indices return a missing view. Lookups can be chained. `exists()` distinguishes missing from a JSON null, and `is_null()` identifies an explicit null.
- Inspect `kind()` or use `as_str()`, `as_bool()`, `as_i64()` and `as_f64()`, which return options. Strings are already decoded UTF-8 slices. Use `as_i64()` to preserve integer precision.

## Format and limits

The `GJP1` header holds the image size and root offset as little-endian u32 values. Each record starts with a tag byte and a little-endian 24-bit count. Strings hold decoded bytes. Numbers occupy 64 bits. Array slots are absolute u32 offsets, object slots are key/value offset pairs. All links point backwards. Sorting object keys and file paths makes output independent of object order, whitespace and directory enumeration order.

Arrays with at least 16 strings, at most 65,535 positions and no other values except null receive a sorted index of u16 positions. These support logarithmic reverse lookup. Other arrays use a linear scan. The index is an implementation detail and does not change lookup results.

The packer accepts up to 4,096 files, 32 directory levels, 16 MiB per file, 64 levels of JSON nesting and a 16 MiB output. Numeric tokens must fit the JSON reader’s 63-byte conversion limit. Integers must fit i64 and floating-point values must be finite. Duplicate object keys are rejected after escape decoding.

Gyr currently represents each input byte as a compile-time value. For tables over roughly 2 MiB on a 64-bit build host, increase `memory` under `[comptime]` in the application manifest or split the data across separate constants.

Run `./test/run.sh jsonpack` for the converter and reader tests.
