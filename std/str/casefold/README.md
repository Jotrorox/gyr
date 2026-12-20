# Unicode case folding

`std.str.casefold` shares the default full case mappings with [the search library](../../../lib/search/README.md).
The checked-in case folding table has no runtime dependencies. To regenerate
it from Unicode's data, verify the input checksum, then run the generator.

```sh
cd std/str/casefold
curl -fsSLo CaseFolding.txt https://www.unicode.org/Public/17.0.0/ucd/CaseFolding.txt
echo 'ff8d8fefbf123574205085d6714c36149eb946d717a0c585c27f0f4ef58c4183  CaseFolding.txt' | shasum -a 256 -c -
LC_ALL=C awk -f tools/folding.awk CaseFolding.txt > folding.gyr
```

The generated data uses Unicode's [license](LICENSE-UNICODE.txt).
