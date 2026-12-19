# In-memory full-text search

Add `search = { lib = "search" }` under `[deps]` in the application's
`gyr.toml`. To use a local checkout, specify a path relative to the
manifest, such as `search = { path = "../lib/search" }`. The package
uses Gyr data stacks and has no external dependencies.

```gyr
use search

fn main() {
    var index = search.new()
    var hits: [search.Hit; >..<] = []
    search.put(&mut index, 42, "Weekly report").unwrap()
    search.put(&mut index, 7, "Report archive").unwrap()

    search.find(&index, "report", 0, &mut hits).unwrap()
    assert(hits.len() == 2 && hits[0].id == 7)
    search.find(&index, "wekly report", 1, &mut hits).unwrap()
    assert(hits.len() == 1 && hits[0].id == 42)
    assert(hits[0].start == 0 && hits[0].end == 13)
}
```

`put` copies a UTF-8 document, replacing any previous text for its `u64`
ID. `remove` returns whether the ID existed. `len` counts live documents.
Replacements and removals leave stale postings until `compact` rebuilds
the index in place. Call it after large batches of changes to reuse that
space. `clear` resets the entire index.

`find` replaces the output array. It searches for a contiguous phrase,
including spaces and punctuation, anywhere in the document. Both inputs
use [Unicode 17.0 default full case folding](https://www.unicode.org/Public/17.0.0/ucd/CaseFolding.txt),
so `Straße` matches `STRASSE` and final sigma matches ordinary sigma.
The comparison is locale-independent and applies no Unicode normalization.
Invalid UTF-8 returns `Error.InvalidUtf8`, leaving an existing document
intact on `put` and clearing the output on `find`.

A zero edit budget selects exact search. A positive budget allows insertions,
deletions and substitutions, each costing one per folded Unicode scalar.
The budget is capped at the folded query length minus one, and an empty
query produces no hits.
Each document contributes its closest match, preferring the earliest start
and then the earliest end in a tie. Use `start..end` to highlight the
original UTF-8 bytes. A match inside an expansion such as `ß` → `ss`
highlights the whole original scalar. Results sort by edit count, start
byte and document ID, all ascending.

## Index and memory

The index stores one UTF-8 copy of each version and one posting per
distinct overlapping trigram per document. It folds ASCII documents in
place. Other documents keep their original bytes for mapping highlights.
Postings use blocks of variable-length unsigned deltas between document
numbers. Highly diverse text with many rare trigrams costs more per byte
than repetitive text. Each index can address at most 4,294,967,295
stored bytes and as many document versions, including stale entries.
`put` returns `Error.TooLarge` before exceeding those bounds. The configured
Gyr data stacks can fill sooner. Size `[memory] data` for the expected
corpus and scratch space, including the largest document and result set.
See [benchmark measurements and commands](../../bench/search/README.md).

For a budget of `k` edits, at least one of `k + 1` disjoint query pieces
must match exactly. Search chooses the rarest trigram from each piece and
verifies the union of their posting lists. If the pieces would be shorter
than three scalars, it checks every live document. Exact verification is
linear using KMP. Fuzzy verification uses a single Levenshtein row and takes
time proportional to the product of query length and candidate text length.

## Maintenance

Run `build/gyr test --locked lib/search/tests` from the repository root.
The checked-in case folding table has no runtime dependencies. To regenerate
it from Unicode's data, verify the input checksum, then run the generator.

```sh
cd lib/search
curl -fsSLo CaseFolding.txt https://www.unicode.org/Public/17.0.0/ucd/CaseFolding.txt
echo 'ff8d8fefbf123574205085d6714c36149eb946d717a0c585c27f0f4ef58c4183  CaseFolding.txt' | shasum -a 256 -c -
LC_ALL=C awk -f tools/folding.awk CaseFolding.txt > src/folding.gyr
```

The generated data uses Unicode's [license](LICENSE-UNICODE.txt).
