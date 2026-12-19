# Search benchmark

Build from the repository root. Run the two workloads as separate processes
to measure peak resident memory independently of the compiler and each other.

```sh
build/gyr build --locked bench/search -o build/search-bench
/usr/bin/time -l build/search-bench 1000000
/usr/bin/time -l build/search-bench 0 docs/*.md src/*.c
```

On Linux use GNU time with `-v` and convert maximum RSS from KiB to bytes.
The first argument selects the number of generated records, defaulting to
one million. Zero skips generation. Subsequent arguments are UTF-8 files,
with each nonempty line indexed as a document. The benchmark manifest
reserves 256 MB per Gyr data stack. Larger inputs may need more space.

The synthetic workload generates shipment records, then looks up 500
ticket numbers exactly and again with one wrong digit. It checks the
leading result's ID and distance on every query. The text workload
searches ten words from compiler terminology ten times each, first
exactly and then with a middle letter replaced. One word, `error`,
intentionally exercises the short-query scan at one edit. Search timings
include all matches, highlight ranges and ranking. They exclude query
construction, assertions and printing. Indexing time includes record
generation or file reads.

## Example run

These measurements come from one run on macOS arm64 with an Apple M5.
Re-run on the target host and representative data for capacity planning.

| Workload | Documents | Input bytes | Peak RSS in bytes | Index time |
| --- | ---: | ---: | ---: | ---: |
| Shipments | 1,000,000 | 55,900,000 | 210,092,032 | 1.807 s |
| Documentation and C source | 218,205 | 7,499,462 | 43,384,832 | 0.520 s |

| Workload | Edits | Queries | Total hits | Mean | p50 | p95 |
| --- | ---: | ---: | ---: | ---: | ---: | ---: |
| Shipments | 0 | 500 | 500 | 2.433 ms | 1.684 ms | 5.017 ms |
| Shipments | 1 | 500 | 500 | 4.975 ms | 3.062 ms | 10.755 ms |
| Documentation and C source | 0 | 100 | 265,740 | 0.888 ms | 0.427 ms | 4.381 ms |
| Documentation and C source | 1 | 100 | 266,760 | 16.055 ms | 7.340 ms | 75.555 ms |

Source counts change with the checkout. The shipment records share many
trigrams, which compress particularly well. A million longer documents
with more varied text will have different memory and latency costs.
